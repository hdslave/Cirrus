// SPDX-License-Identifier: MIT
#include "tape.h"

#include <cassert>
#include <cstdlib>

namespace cirrus
{

namespace
{
#if ! CIRRUS_NEON
inline int16_t toWord(float x)
{
    const float v = x * 32767.0f;
    if (v >= 32767.0f)
        return 32767;
    if (v <= -32768.0f)
        return -32768;
    return static_cast<int16_t>(static_cast<int32_t>(v));
}
#endif

// 8-bit mu-law and back.
#if CIRRUS_NEON
CIRRUS_INLINE int16x4_t compand(int16x4_t word)
{
    // As MuLaw does it: five bits from the highest one on stay, and half of what the last of them is worth is added.
    const int16x4_t v = vmin_s16(vadd_s16(vreinterpret_s16_u16(vshr_n_u16(vreinterpret_u16_s16(vabs_s16(word)), 2)), vdup_n_s16(33)),
                                 vdup_n_s16(8191));
    const int16x4_t half = vsub_s16(vdup_n_s16(10), vclz_s16(v)); // the place of the bit that is added
    const int16x4_t bit = vshl_s16(vdup_n_s16(1), half), rest = vsub_s16(vadd_s16(bit, bit), vdup_n_s16(1));
    const int16x4_t magnitude = vshl_n_s16(vsub_s16(vadd_s16(vbic_s16(v, rest), bit), vdup_n_s16(33)), 2);
    const int16x4_t sign = vshr_n_s16(word, 15);
    return vsub_s16(veor_s16(magnitude, sign), sign);
}
#else
inline int16_t compand(int16_t word) { return MuLaw::value(MuLaw::code(word)); }
#endif

// The weights of the four points around a place between the middle two, for four places at once in 2.14 fixed point.
// Written once for one lane; the vector version below does the same steps with the same rounding.
inline int32_t roundingHigh(int32_t a, int32_t b) { return (2 * a * b + 0x8000) >> 16; } // vqrdmulh
inline void weights(uint32_t phase, int32_t w[4])
{
    const int32_t f = static_cast<int32_t>((phase & 0xffff) >> 1);
    const int32_t f2 = roundingHigh(f, f), f3 = roundingHigh(f2, f);
    const int32_t a = f2 - f3, b = f - f2;
    w[3] = -((a + 2) >> 2);
    w[0] = -((b - a + 2) >> 2);
    w[2] = (f >> 1) - (b >> 2) + ((a + a + a) >> 2);
    w[1] = 16384 - w[0] - w[2] - w[3];
}

template <bool stereo, bool wraps> CIRRUS_NOINLINE void playScalar(const Tape& tape, const Run& run)
{
    const int size = tape.capacity();
    const int16_t* data = tape.data;
    int32_t phase = static_cast<int32_t>(run.phase);
    constexpr float kScale = 1.0f / 536870912.0f; // 2^-29: 15 bits of sound, 14 of weight
    for (int k = 0; k < run.frames; ++k, phase += run.step)
    {
        int at = run.position + (phase >> 16);
        if (wraps)
        {
            if (at >= size)
                at -= size;
            if (at < 0)
                at += size;
        }
        int32_t w[4];
        weights(static_cast<uint32_t>(phase), w);
        const float e = run.envelope[k];
        if (stereo)
        {
            const int16_t* p = data + 2 * at;
            const int32_t l = p[0] * w[0] + p[2] * w[1] + p[4] * w[2] + p[6] * w[3];
            const int32_t r = p[1] * w[0] + p[3] * w[1] + p[5] * w[2] + p[7] * w[3];
            const float fl = static_cast<float>(l) * kScale * e, fr = static_cast<float>(r) * kScale * e;
            run.outL[k] = run.outL[k] + fl * run.ll + fr * run.lr;
            run.outR[k] = run.outR[k] + fl * run.rl + fr * run.rr;
        }
        else
        {
            const int16_t* p = data + at;
            const int32_t m = p[0] * w[0] + p[1] * w[1] + p[2] * w[2] + p[3] * w[3];
            const float fm = static_cast<float>(m) * kScale * e;
            run.outL[k] = run.outL[k] + fm * run.ll;
            run.outR[k] = run.outR[k] + fm * run.rl;
        }
    }
}

#if CIRRUS_NEON
struct Weights
{
    int16x4_t w0, w1, w2, w3;
};
CIRRUS_INLINE Weights weightsOf(uint32x4_t phase)
{
    const int16x4_t f = vreinterpret_s16_u16(vshr_n_u16(vmovn_u32(phase), 1));
    const int16x4_t f2 = vqrdmulh_s16(f, f), f3 = vqrdmulh_s16(f2, f);
    const int16x4_t a = vsub_s16(f2, f3), b = vsub_s16(f, f2);
    Weights w;
    w.w3 = vneg_s16(vrshr_n_s16(a, 2));
    w.w0 = vneg_s16(vrshr_n_s16(vsub_s16(b, a), 2));
    w.w2 = vadd_s16(vsub_s16(vshr_n_s16(f, 1), vshr_n_s16(b, 2)), vshr_n_s16(vadd_s16(vadd_s16(a, a), a), 2));
    w.w1 = vsub_s16(vsub_s16(vsub_s16(vdup_n_s16(16384), w.w0), w.w2), w.w3);
    return w;
}

// Four frames of two sides under the envelope, added to the output. `cross`: some of each side goes to the other.
template <bool cross> struct Mixer
{
    float32x4_t ll, lr, rl, rr;
    explicit Mixer(const Run& run) : ll(vdupq_n_f32(run.ll)), rr(vdupq_n_f32(run.rr))
    {
        if (cross)
        {
            lr = vdupq_n_f32(run.lr);
            rl = vdupq_n_f32(run.rl);
        }
    }
    CIRRUS_INLINE void add(int32x4_t left, int32x4_t right, float32x4_t envelope, float* outL, float* outR) const
    {
        const float32x4_t l = vmulq_f32(vcvtq_n_f32_s32(left, 29), envelope), r = vmulq_f32(vcvtq_n_f32_s32(right, 29), envelope);
        float32x4_t a = vaddq_f32(vld1q_f32(outL), vmulq_f32(l, ll)), b = vld1q_f32(outR);
        if (cross)
        {
            a = vaddq_f32(a, vmulq_f32(r, lr));
            b = vaddq_f32(b, vmulq_f32(l, rl));
        }
        vst1q_f32(outL, a);
        vst1q_f32(outR, vaddq_f32(b, vmulq_f32(r, rr)));
    }
};

// At exactly the recorded pitch, forwards or backwards, every frame has the same weights and lies next to the one before:
// less than half the work, for the same bits.
template <bool forwards, bool cross> CIRRUS_NOINLINE void playStill(const Tape& tape, const Run& run)
{
    int32_t w[4];
    weights(run.phase, w);
    const int16x4_t w0 = vdup_n_s16(static_cast<int16_t>(w[0])), w1 = vdup_n_s16(static_cast<int16_t>(w[1]));
    const int16x4_t w2 = vdup_n_s16(static_cast<int16_t>(w[2])), w3 = vdup_n_s16(static_cast<int16_t>(w[3]));
    auto sum = [&](int16x4_t a, int16x4_t b) __attribute__((always_inline)) {
        int32x4_t x = vmull_s16(a, w0);
        x = vmlal_s16(x, vext_s16(a, b, 1), w1);
        x = vmlal_s16(x, vext_s16(a, b, 2), w2);
        return vmlal_s16(x, vext_s16(a, b, 3), w3);
    };
    const Mixer<cross> mixer(run);
    const float* e = run.envelope;
    float* outL = run.outL;
    float* outR = run.outR;
    const int16_t* p = tape.data + 2 * (run.position + (forwards ? 4 : 1));
    int16x4x2_t near = vld2_s16(forwards ? p - 8 : p); // the four frames that both this group and the last one need
    for (int k = run.frames; k > 0; k -= 4, e += 4, outL += 4, outR += 4)
    {
        int32x4_t l, r;
        if (forwards)
        {
            const int16x4x2_t next = vld2_s16(p);
            p += 8;
            __builtin_prefetch(p + 24);
            l = sum(near.val[0], next.val[0]);
            r = sum(near.val[1], next.val[1]);
            near = next;
        }
        else
        {
            p -= 8;
            const int16x4x2_t next = vld2_s16(p);
            __builtin_prefetch(p - 32);
            l = vrev64q_s32(sum(next.val[0], near.val[0]));
            r = vrev64q_s32(sum(next.val[1], near.val[1]));
            l = vcombine_s32(vget_high_s32(l), vget_low_s32(l));
            r = vcombine_s32(vget_high_s32(r), vget_low_s32(r));
            near = next;
        }
        mixer.add(l, r, vld1q_f32(e), outL, outR);
    }
}

template <bool stereo, bool wraps, bool cross> CIRRUS_NOINLINE void playVector(const Tape& tape, const Run& run)
{
    const int size = tape.capacity();
    const int32_t step = run.step;
    int32_t phase = static_cast<int32_t>(run.phase);
    const int16_t* const base = tape.data + (stereo ? 2 : 1) * run.position;
    const int32_t first[4] = {phase, phase + step, phase + 2 * step, phase + 3 * step};
    uint32x4_t phases = vreinterpretq_u32_s32(vld1q_s32(first));
    const uint32x4_t stride = vdupq_n_u32(static_cast<uint32_t>(4 * step));
    const Mixer<cross> mixer(run);
    const float* e = run.envelope;
    float* outL = run.outL;
    float* outR = run.outR;
    // How far ahead the next block will read: the unit's processor fetches nothing by itself.
    const int ahead = ((step * 8) >> 14) + (step >= 0 ? 32 : -32);

    auto frame = [&](int32_t ph) -> const int16_t* {
        if (! wraps)
            return base + (stereo ? 2 : 1) * (ph >> 16);
        int at = run.position + (ph >> 16);
        if (at >= size)
            at -= size;
        if (at < 0)
            at += size;
        return tape.data + (stereo ? 2 : 1) * at;
    };

    for (int k = run.frames; k > 0; k -= 4)
    {
        const int16_t* p0 = frame(phase);
        phase += step;
        const int16_t* p1 = frame(phase);
        phase += step;
        const int16_t* p2 = frame(phase);
        phase += step;
        const int16_t* p3 = frame(phase);
        phase += step;
        const Weights w = weightsOf(phases);
        phases = vaddq_u32(phases, stride);
        const float32x4_t env = vld1q_f32(e);
        e += 4;
        if (stereo)
        {
            __builtin_prefetch(reinterpret_cast<const char*>(p3) + ahead);
            const int32x4x2_t t01 = vtrnq_s32(vreinterpretq_s32_s16(vld1q_s16(p0)), vreinterpretq_s32_s16(vld1q_s16(p1)));
            const int32x4x2_t t23 = vtrnq_s32(vreinterpretq_s32_s16(vld1q_s16(p2)), vreinterpretq_s32_s16(vld1q_s16(p3)));
            const int16x4x2_t w0 = vzip_s16(w.w0, w.w0), w1 = vzip_s16(w.w1, w.w1);
            const int16x4x2_t w2 = vzip_s16(w.w2, w.w2), w3 = vzip_s16(w.w3, w.w3);
            const int16x8_t a0 = vreinterpretq_s16_s32(t01.val[0]), a1 = vreinterpretq_s16_s32(t01.val[1]);
            const int16x8_t b0 = vreinterpretq_s16_s32(t23.val[0]), b1 = vreinterpretq_s16_s32(t23.val[1]);
            int32x4_t s01 = vmull_s16(vget_low_s16(a0), w0.val[0]);
            s01 = vmlal_s16(s01, vget_low_s16(a1), w1.val[0]);
            s01 = vmlal_s16(s01, vget_high_s16(a0), w2.val[0]);
            s01 = vmlal_s16(s01, vget_high_s16(a1), w3.val[0]);
            int32x4_t s23 = vmull_s16(vget_low_s16(b0), w0.val[1]);
            s23 = vmlal_s16(s23, vget_low_s16(b1), w1.val[1]);
            s23 = vmlal_s16(s23, vget_high_s16(b0), w2.val[1]);
            s23 = vmlal_s16(s23, vget_high_s16(b1), w3.val[1]);
            const int32x4x2_t sides = vuzpq_s32(s01, s23);
            mixer.add(sides.val[0], sides.val[1], env, outL, outR);
        }
        else
        {
            __builtin_prefetch(reinterpret_cast<const char*>(p3) + (ahead >> 1));
            const int16x4x2_t t01 = vtrn_s16(vld1_s16(p0), vld1_s16(p1));
            const int16x4x2_t t23 = vtrn_s16(vld1_s16(p2), vld1_s16(p3));
            const int32x2x2_t even = vtrn_s32(vreinterpret_s32_s16(t01.val[0]), vreinterpret_s32_s16(t23.val[0]));
            const int32x2x2_t odd = vtrn_s32(vreinterpret_s32_s16(t01.val[1]), vreinterpret_s32_s16(t23.val[1]));
            int32x4_t s = vmull_s16(vreinterpret_s16_s32(even.val[0]), w.w0);
            s = vmlal_s16(s, vreinterpret_s16_s32(odd.val[0]), w.w1);
            s = vmlal_s16(s, vreinterpret_s16_s32(even.val[1]), w.w2);
            s = vmlal_s16(s, vreinterpret_s16_s32(odd.val[1]), w.w3);
            const float32x4_t m = vmulq_f32(vcvtq_n_f32_s32(s, 29), env);
            vst1q_f32(outL, vaddq_f32(vld1q_f32(outL), vmulq_f32(m, mixer.ll)));
            vst1q_f32(outR, vaddq_f32(vld1q_f32(outR), vmulq_f32(m, mixer.rl)));
        }
        outL += 4;
        outR += 4;
    }
}
#endif

inline bool crossesEnd(const Tape& tape, const Run& run)
{
    const int frames = (run.frames + 3) & ~3;
    const int64_t end = static_cast<int64_t>(run.phase) + static_cast<int64_t>(run.step) * frames;
    const int last = run.position + static_cast<int>(end >> 16);
    // The players count in 32 bits and wrap around the tape once.
    assert(run.frames > 0 && run.frames <= kBlock && run.phase < 65536);
    assert(run.position >= 0 && run.position < tape.capacity());
    assert(std::abs(end) < (int64_t{1} << 31) && std::abs(end >> 16) < tape.capacity());
    return last >= tape.capacity() || last < 0;
}
} // namespace

void Tape::write(const float* l, const float* r, Character character, float g0, float g1)
{
    int16_t* const out = data + channels() * head;
    const F4 step = splat((g1 - g0) * (4.0f / kBlock));
    F4 gain = ramp4(g0, (g1 - g0) * (1.0f / kBlock));
#if CIRRUS_NEON
    const float32x4_t scale = vdupq_n_f32(32767.0f);
    const int16x4_t keep = vdup_n_s16(character == kCold || character == kTape ? ~15 : ~0);
    const auto rounded = [&](int16x4_t w) { return character == kWornTape ? compand(w) : vand_s16(w, keep); };
    for (int k = 0; k < kBlock; k += 4)
    {
        const F4 a = load(l + k), b = load(r + k);
        if (stereo)
        {
            int16x4x2_t w;
            w.val[0] = rounded(vqmovn_s32(vcvtq_s32_f32(vmulq_f32((a * gain).v, scale))));
            w.val[1] = rounded(vqmovn_s32(vcvtq_s32_f32(vmulq_f32((b * gain).v, scale))));
            vst2_s16(out + 2 * k, w);
        }
        else
            vst1_s16(out + k, rounded(vqmovn_s32(vcvtq_s32_f32(vmulq_f32(((a + b) * splat(0.5f) * gain).v, scale)))));
        gain = gain + step;
    }
#else
    for (int k = 0; k < kBlock; k += 4)
    {
        float a[4], b[4];
        if (stereo)
        {
            store(a, load(l + k) * gain);
            store(b, load(r + k) * gain);
            for (int i = 0; i < 4; ++i)
            {
                out[2 * (k + i)] = toWord(a[i]);
                out[2 * (k + i) + 1] = toWord(b[i]);
            }
        }
        else
        {
            store(a, (load(l + k) + load(r + k)) * splat(0.5f) * gain);
            for (int i = 0; i < 4; ++i)
                out[k + i] = toWord(a[i]);
        }
        gain = gain + step;
    }
    const int count = kBlock * channels();
    if (character == kCold || character == kTape)
        for (int i = 0; i < count; ++i)
            out[i] = static_cast<int16_t>(out[i] & ~15);
    else if (character == kWornTape)
        for (int i = 0; i < count; ++i)
            out[i] = compand(out[i]);
#endif
    if (head == 0)
        std::memcpy(data + words, data, sizeof(int16_t) * static_cast<size_t>(kGuard * channels()));
    head += kBlock;
    if (head >= capacity())
        head = 0;
    recorded = std::min(recorded + kBlock, capacity());
}

uint8_t Tape::loudness(const float* l, const float* r)
{
    F4 m = splat(0.0f);
    for (int k = 0; k < kBlock; k += 4)
        m = vmax(m, vmax(vabs(load(l + k)), vabs(load(r + k))));
    return static_cast<uint8_t>(std::min(peakOf(m), 1.0f) * 255.0f);
}

void playPlain(const Tape& tape, const Run& run)
{
    if (tape.stereo)
        playScalar<true, true>(tape, run);
    else
        playScalar<false, true>(tape, run);
}

void play(const Tape& tape, const Run& run)
{
    const bool wraps = crossesEnd(tape, run);
#if CIRRUS_NEON
    const bool cross = run.lr != 0.0f || run.rl != 0.0f;
    if (! tape.stereo)
        wraps ? playVector<false, true, true>(tape, run) : playVector<false, false, true>(tape, run);
    else if (wraps)
        playVector<true, true, true>(tape, run);
    else if (run.step == 65536)
        cross ? playStill<true, true>(tape, run) : playStill<true, false>(tape, run);
    else if (run.step == -65536)
        cross ? playStill<false, true>(tape, run) : playStill<false, false>(tape, run);
    else
        cross ? playVector<true, false, true>(tape, run) : playVector<true, false, false>(tape, run);
#else
    if (tape.stereo)
        wraps ? playScalar<true, true>(tape, run) : playScalar<true, false>(tape, run);
    else
        wraps ? playScalar<false, true>(tape, run) : playScalar<false, false>(tape, run);
#endif
}

} // namespace cirrus
