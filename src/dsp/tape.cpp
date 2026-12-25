// SPDX-License-Identifier: MIT
#include "tape.h"

#include <cassert>
#include <cstdlib>

namespace cirrus
{

namespace
{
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

// The weights of the four points around a place between the middle two, in 1.15 fixed point: a cubic B-spline. They add
// up to 1 to the last bit. Written once for one lane; the vector version below does the same steps with the same rounding.
inline int32_t roundingHigh(int32_t a, int32_t b) { return (2 * a * b + 0x8000) >> 16; } // vqrdmulh
constexpr int32_t kSixth = 5461, kTwoThirds = 21845;
inline void weights(uint32_t phase, int32_t w[4])
{
    const int32_t f = static_cast<int32_t>((phase & 0xffff) >> 1);
    const int32_t f2 = roundingHigh(f, f), f3 = roundingHigh(f2, f);
    w[3] = roundingHigh(f3, kSixth);
    w[0] = kSixth - ((f - f2) >> 1) - w[3];
    w[1] = kTwoThirds - f2 + (f3 >> 1);
    w[2] = 32768 - w[0] - w[1] - w[3];
}

// A ring at one of the rates, and where a run stands in it.
struct Lane
{
    const int16_t* data;
    int size;     // frames
    int position; // of the first of the four points
    uint32_t phase;
    int32_t step;
};

template <bool stereo, bool wraps> CIRRUS_NOINLINE void playScalar(const Lane& lane, const Run& run)
{
    const int size = lane.size;
    const int16_t* data = lane.data;
    int32_t phase = static_cast<int32_t>(lane.phase);
    constexpr float kScale = 1.0f / 536870912.0f; // 2^-29: 14 bits of sound, 15 of weight
    for (int k = 0; k < run.frames; ++k, phase += lane.step)
    {
        int at = lane.position + (phase >> 16);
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
    Weights w;
    w.w3 = vqrdmulh_s16(f3, vdup_n_s16(kSixth));
    w.w0 = vsub_s16(vsub_s16(vdup_n_s16(kSixth), vhsub_s16(f, f2)), w.w3);
    w.w1 = vadd_s16(vsub_s16(vdup_n_s16(kTwoThirds), f2), vshr_n_s16(f3, 1));
    // 32768 less the others, which fits in 16 bits again: without a sign, where running over is allowed.
    const uint16x4_t others = vreinterpret_u16_s16(vadd_s16(vadd_s16(w.w0, w.w1), w.w3));
    w.w2 = vreinterpret_s16_u16(vsub_u16(vdup_n_u16(32768), others));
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
template <bool forwards, bool cross> CIRRUS_NOINLINE void playStill(const Lane& lane, const Run& run)
{
    int32_t w[4];
    weights(lane.phase, w);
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
    const int16_t* p = lane.data + 2 * (lane.position + (forwards ? 4 : 1));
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

template <bool stereo, bool wraps, bool cross> CIRRUS_NOINLINE void playVector(const Lane& lane, const Run& run)
{
    const int size = lane.size;
    const int32_t step = lane.step;
    int32_t phase = static_cast<int32_t>(lane.phase);
    const int16_t* const base = lane.data + (stereo ? 2 : 1) * lane.position;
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
        int at = lane.position + (ph >> 16);
        if (at >= size)
            at -= size;
        if (at < 0)
            at += size;
        return lane.data + (stereo ? 2 : 1) * at;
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

// Finds the ring for a run, and says whether the run passes that ring's end.
inline bool laneOf(const Tape& tape, const Run& run, Lane& lane)
{
    const int capacity = tape.capacity();
    const int frames = (run.frames + 3) & ~3;
    // The players count in 32 bits and wrap around the tape once.
    assert(run.frames > 0 && run.frames <= kBlock && run.phase < 65536);
    assert(run.position >= 0 && run.position < capacity);
    assert(std::abs(static_cast<int64_t>(run.phase) + static_cast<int64_t>(run.step) * frames) < (int64_t{1} << 31));
    assert(static_cast<int>(std::abs(static_cast<int64_t>(run.step) * frames) >> 16) < capacity);

    int rate = 0;
    const int32_t speed = run.step < 0 ? -run.step : run.step;
    if (speed >= Tape::kFast)
    {
        rate = speed < Tape::kFaster ? 1 : (speed < Tape::kFastest ? 2 : 3);
        // The slower rings end a little earlier.
        const int furthest = run.position + 1 + (run.step > 0 ? static_cast<int>((static_cast<int64_t>(run.step) * frames) >> 16) + 1 : 1);
        int left = tape.head - furthest;
        while (left < 0)
            left += capacity;
        while (rate > 0 && left < Tape::lagOf(rate) + (3 << rate))
            --rate;
        if (tape.slowed < Tape::kAlways)
        {
            // Not everything is in the slower rings.
            const int back = run.step < 0 ? static_cast<int>((static_cast<int64_t>(speed) * frames) >> 16) + 1 : 0;
            int age = tape.head - (run.position - back - (3 << rate));
            while (age < 0)
                age += capacity;
            while (age > capacity)
                age -= capacity;
            if (age > tape.slowed)
                rate = 0;
        }
    }
    lane.data = tape.ring(rate);
    lane.size = capacity >> rate;
    lane.step = run.step >> rate;
    if (rate == 0)
    {
        lane.position = run.position;
        lane.phase = run.phase;
    }
    else
    {
        const int middle = run.position + 1 + Tape::lagOf(rate);
        const uint32_t part = static_cast<uint32_t>(middle & ((1 << rate) - 1));
        lane.phase = ((part << 16) | run.phase) >> rate;
        lane.position = (middle >> rate) - 1;
        if (lane.position >= lane.size)
            lane.position -= lane.size;
        if (lane.position < 0)
            lane.position += lane.size;
    }
    const int last = lane.position + static_cast<int>((static_cast<int64_t>(lane.phase) + static_cast<int64_t>(lane.step) * frames) >> 16);
    return last >= lane.size || last < 0;
}

// ---------------------------------------------------------------- writing

// The spline's weights for n frames of sound; x points at the first, and four frames after the last must be there.
template <int n> CIRRUS_INLINE void spline(const float* x, float* y)
{
#if CIRRUS_NEON
    // Every sound is loaded once.
    const float32x4_t c = vld1q_f32(kSplineWeight + 1);
    const float32x2_t c12 = vget_low_f32(c), c34 = vget_high_f32(c);
    const float32x4_t c0 = vdupq_n_f32(kSplineWeight[0]);
    float32x4_t before = vld1q_f32(x - 4), now = vld1q_f32(x);
    for (int k = 0; k < n; k += 4)
    {
        const float32x4_t after = vld1q_f32(x + 4 + k);
        float32x4_t v = vmulq_f32(now, c0);
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(before, now, 3), vextq_f32(now, after, 1)), c12, 0));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(before, now, 2), vextq_f32(now, after, 2)), c12, 1));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(before, now, 1), vextq_f32(now, after, 3)), c34, 0));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(before, after), c34, 1));
        vst1q_f32(y + k, v);
        before = now;
        now = after;
    }
#else
    const F4 c0 = splat(kSplineWeight[0]), c1 = splat(kSplineWeight[1]), c2 = splat(kSplineWeight[2]);
    const F4 c3 = splat(kSplineWeight[3]), c4 = splat(kSplineWeight[4]);
    for (int k = 0; k < n; k += 4, x += 4)
        store(y + k, load(x) * c0 + (load(x - 1) + load(x + 1)) * c1 + (load(x - 2) + load(x + 2)) * c2
                         + (load(x - 3) + load(x + 3)) * c3 + (load(x - 4) + load(x + 4)) * c4);
#endif
}

// Every second frame of x with the upper half of its spectrum taken away: 2 n + 24 frames in, n out. The first output
// stands for x[14].
template <int n> CIRRUS_INLINE void halve(const float* x, float* y)
{
    static constexpr float kHalfBand[6] = {0.312388033f, -0.0895878375f, 0.0392104209f, -0.0166763712f, 0.0057277622f, -0.0010620072f};
#if CIRRUS_NEON
    const float32x2_t c01 = vld1_f32(kHalfBand), c23 = vld1_f32(kHalfBand + 2), c45 = vld1_f32(kHalfBand + 4);
    float32x4x2_t t = vld2q_f32(x);
    float32x4_t o0 = t.val[1];
    t = vld2q_f32(x + 8);
    float32x4_t e1 = t.val[0], o1 = t.val[1];
    t = vld2q_f32(x + 16);
    float32x4_t e2 = t.val[0], o2 = t.val[1];
    for (int k = 0; k < n; k += 4)
    {
        t = vld2q_f32(x + 24 + 2 * k);
        const float32x4_t o3 = t.val[1];
        float32x4_t v = vmulq_f32(vextq_f32(e1, e2, 3), vdupq_n_f32(0.5f));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(o1, o2, 2), vextq_f32(o1, o2, 3)), c01, 0));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(o1, o2, 1), o2), c01, 1));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(o1, vextq_f32(o2, o3, 1)), c23, 0));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(o0, o1, 3), vextq_f32(o2, o3, 2)), c23, 1));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(o0, o1, 2), vextq_f32(o2, o3, 3)), c45, 0));
        v = vaddq_f32(v, vmulq_lane_f32(vaddq_f32(vextq_f32(o0, o1, 1), o3), c45, 1));
        vst1q_f32(y + k, v);
        o0 = o1;
        o1 = o2;
        o2 = o3;
        e1 = e2;
        e2 = t.val[0];
    }
#else
    alignas(16) float even[n + 12], odd[n + 12];
    for (int k = 0; k < n + 12; k += 4)
        split(x + 2 * k, even + k, odd + k);
    const float* o = odd;
    auto pair = [&o](int a, int b, int c) { return (load(o + a) + load(o + b)) * splat(kHalfBand[c]); };
    for (int k = 0; k < n; k += 4, o += 4)
        store(y + k, load(even + 7 + k) * splat(0.5f) + pair(6, 7, 0) + pair(5, 8, 1) + pair(4, 9, 2) + pair(3, 10, 3) + pair(2, 11, 4)
                         + pair(1, 12, 5));
#endif
}

// How a character rounds: to steps of 1 << coarse, or by mu-law with a noise as strong as its smallest step.
struct Rounding
{
    int coarse, noise;
};
constexpr Rounding kRounding[kCharacters] = {{0, 0}, {3, 3}, {3, 3}, {0, 3}};

// To words, `sides` of them next to each other. The noise is the difference of two throws of the dice in a row, so it has
// the least where the ear hears best. `thrown` holds the last throw for each side.
template <int sides>
CIRRUS_NOINLINE void toWords(const float* const* x, int n, Character character, bool dither, uint32_t* dice, uint32_t* thrown,
                             int16_t* out)
{
    const Rounding r = kRounding[character];
    const int32_t near = 128 << r.coarse, down = (256 << r.coarse) - 1, keep = ~((1 << r.coarse) - 1);
#if CIRRUS_NEON
    uint32x4_t d = vld1q_u32(dice), before[2] = {vdupq_n_u32(thrown[0]), vdupq_n_u32(thrown[1])};
    const float32x4_t scale = vdupq_n_f32(Tape::kFull * 256.0f);
    const int32x4_t half = vdupq_n_s32(near), toZero = vdupq_n_s32(down), left = vdupq_n_s32(r.noise);
    const int16x4_t mask = vdup_n_s16(static_cast<int16_t>(keep));
    auto word = [&](int c, int k) __attribute__((always_inline)) {
        int32x4_t v = vcvtq_s32_f32(vmulq_f32(vld1q_f32(x[c] + k), scale));
        if (dither)
        {
            d = vmlaq_u32(vdupq_n_u32(1013904223u), d, vdupq_n_u32(1664525u));
            const uint32x4_t now = vshrq_n_u32(d, 24);
            const int32x4_t noise = vreinterpretq_s32_u32(vsubq_u32(now, vextq_u32(before[c], now, 3)));
            before[c] = now;
            v = vaddq_s32(vaddq_s32(v, vshlq_s32(noise, left)), half);
        }
        else
            v = vaddq_s32(v, vandq_s32(vshrq_n_s32(v, 31), toZero));
        const int16x4_t w = vand_s16(vqshrn_n_s32(v, 8), mask);
        return character == kWornTape ? compand(w) : w;
    };
    for (int k = 0; k < n; k += 4)
    {
        const int16x4_t w = word(0, k);
        if (sides == 2)
        {
            const int16x4x2_t both = {{w, word(1, k)}};
            vst2_s16(out + 2 * k, both);
        }
        else
            vst1_s16(out + k, w);
    }
    vst1q_u32(dice, d);
    for (int c = 0; c < sides; ++c)
        thrown[c] = vgetq_lane_u32(before[c], 3);
#else
    for (int at = 0; at < n; at += 4)
        for (int c = 0; c < sides; ++c)
            for (int lane = 0; lane < 4; ++lane)
            {
                const int k = at + lane;
                auto v = static_cast<int32_t>(x[c][k] * (Tape::kFull * 256.0f));
                if (dither)
                {
                    dice[lane] = dice[lane] * 1664525u + 1013904223u;
                    const uint32_t now = dice[lane] >> 24;
                    v += static_cast<int32_t>(now - thrown[c]) * (1 << r.noise) + near;
                    thrown[c] = now;
                }
                else
                    v += (v >> 31) & down;
                v >>= 8;
                const auto w = static_cast<int16_t>(std::min(std::max(v, -32768), 32767) & keep);
                out[sides * k + c] = character == kWornTape ? compand(w) : w;
            }
#endif
}
} // namespace

namespace
{
// The clean tape at the full rate: what rounding leaves over goes into the next frame. That moves the noise from where the
// ear is keen to the top of the spectrum. The noise is as in toWords.
template <int sides>
CIRRUS_NOINLINE void toFineWords(const float* const* x, int32_t* left, uint32_t* dice, uint32_t* thrown, int16_t* out)
{
#if CIRRUS_NEON
    uint32x4_t d = vld1q_u32(dice), before[2] = {vdupq_n_u32(thrown[0]), vdupq_n_u32(thrown[1])};
    const float32x4_t scale = vdupq_n_f32(Tape::kFull * 256.0f);
    auto noisy = [&](int c, int k) __attribute__((always_inline)) {
        d = vmlaq_u32(vdupq_n_u32(1013904223u), d, vdupq_n_u32(1664525u));
        const uint32x4_t now = vshrq_n_u32(d, 24);
        const int32x4_t v = vaddq_s32(vcvtq_s32_f32(vmulq_f32(vld1q_f32(x[c] + k), scale)),
                                      vreinterpretq_s32_u32(vsubq_u32(now, vextq_u32(before[c], now, 3))));
        before[c] = now;
        return v;
    };
    int32x2_t e = vld1_s32(left);
    auto step = [&e](int32x2_t v) __attribute__((always_inline)) { // both sides of one frame
        e = vadd_s32(e, v);
        const int32x2_t w = vrshr_n_s32(e, 8);
        e = vsub_s32(e, vshl_n_s32(w, 8));
        return w;
    };
    for (int k = 0; k < kBlock; k += 4)
    {
        const int32x4_t a = noisy(0, k);
        const int32x4x2_t both = vzipq_s32(a, sides == 2 ? noisy(1, k) : a);
        const int32x2_t w0 = step(vget_low_s32(both.val[0])), w1 = step(vget_high_s32(both.val[0]));
        const int32x2_t w2 = step(vget_low_s32(both.val[1])), w3 = step(vget_high_s32(both.val[1]));
        const int16x4_t first = vqmovn_s32(vcombine_s32(w0, w1)), second = vqmovn_s32(vcombine_s32(w2, w3));
        if (sides == 2)
            vst1q_s16(out + 2 * k, vcombine_s16(first, second));
        else
            vst1_s16(out + k, vuzp_s16(first, second).val[0]);
    }
    vst1_s32(left, e);
    vst1q_u32(dice, d);
    for (int c = 0; c < sides; ++c)
        thrown[c] = vgetq_lane_u32(before[c], 3);
#else
    for (int at = 0; at < kBlock; at += 4)
        for (int c = 0; c < sides; ++c)
            for (int lane = 0; lane < 4; ++lane)
            {
                const int k = at + lane;
                dice[lane] = dice[lane] * 1664525u + 1013904223u;
                const uint32_t now = dice[lane] >> 24;
                left[c] += static_cast<int32_t>(x[c][k] * (Tape::kFull * 256.0f)) + static_cast<int32_t>(now - thrown[c]);
                thrown[c] = now;
                const int32_t w = (left[c] + 128) >> 8;
                left[c] -= w * 256;
                out[sides * k + c] = static_cast<int16_t>(std::min(std::max(w, -32768), 32767));
            }
#endif
}

// The last frames of a line move to its start, where the next block's filters look for them.
template <int n> CIRRUS_INLINE void carry(float* x, int frames)
{
    for (int k = 0; k < n; k += 4)
        store(x + k, load(x + frames + k));
}
} // namespace

void Tape::settle()
{
    if (silent_)
        return;
    side_[0] = side_[1] = Side();
    left_[0] = left_[1] = 0;
    silent_ = true;
}

// Writes the block that is in side_ to the rings from `first` on, up to `last`.
template <int sides> CIRRUS_NOINLINE void Tape::writeRings(Character character, bool dither, int first, int last)
{
    alignas(16) float y[2][kBlock];
    const float* const lines[2] = {y[0], y[1]};
    for (int rate = 0; rate <= last; ++rate)
    {
        for (int c = 0; c < sides; ++c)
        {
            Side& s = side_[c];
            constexpr int kFrom = kBefore - 4;
            if (rate == 0)
            {
                if (first == 0)
                    spline<kBlock>(s.in + kFrom, y[c]);
                if (last > 0)
                    halve<kBlock / 2>(s.in, s.half + kBefore);
                carry<kBefore>(s.in, kBlock);
            }
            else if (rate == 1)
            {
                spline<kBlock / 2>(s.half + kFrom, y[c]);
                halve<kBlock / 4>(s.half, s.quarter + kBefore);
                carry<kBefore>(s.half, kBlock / 2);
            }
            else if (rate == 2)
            {
                spline<kBlock / 4>(s.quarter + kFrom, y[c]);
                halve<kBlock / 8>(s.quarter, s.eighth + kBefore);
                carry<kBefore>(s.quarter, kBlock / 4);
            }
            else
            {
                spline<kBlock / 8>(s.eighth + kFrom, y[c]);
                store(s.eighth + kFrom - 4, load(s.eighth + kFrom)); // only the spline looks back in this one
                store(s.eighth + kFrom, load(s.eighth + kFrom + 4));
            }
        }
        if (rate < first)
            continue;
        int16_t* const ringStart = data + offsetOf(words, rate);
        int16_t* const out = ringStart + sides * (head >> rate);
        if (rate == 0 && character == kClean && dither)
            toFineWords<sides>(lines, left_, noise_.dice, noise_.thrown[0], out);
        else
            toWords<sides>(lines, kBlock >> rate, character, dither, noise_.dice, noise_.thrown[rate], out);
        if (head == 0) // the slowest ring's first block is as long as the guard
            std::memcpy(ringStart + (words >> rate), ringStart, sizeof(int16_t) * static_cast<size_t>(kGuard * sides));
    }
    head += kBlock;
    if (head >= capacity())
        head = 0;
}

void Tape::lead()
{
    const int n = channels();
    for (int rate = 0; rate < kRates; ++rate)
    {
        int16_t* const ring = data + offsetOf(words, rate);
        std::memset(ring, 0, sizeof(int16_t) * static_cast<size_t>((kLead >> rate) * n));
        std::memset(ring + (words >> rate), 0, sizeof(int16_t) * static_cast<size_t>(kGuard * n));
    }
    head = recorded = kLead;
    if (slowed != kAlways)
        slowed += kLead;
}
void Tape::write(const float* l, const float* r, Character character, float g0, float g1, bool dither, bool slower)
{
    // The slower rings hold nothing useful until their filters have heard enough.
    slowed = ! slower ? -8 * kBefore : (slowed >= capacity() ? kAlways : slowed + kBlock);
    const F4 step = splat((g1 - g0) * (4.0f / kBlock));
    F4 gain = ramp4(g0, (g1 - g0) * (1.0f / kBlock)), most = splat(0.0f);
    for (int k = 0; k < kBlock; k += 4)
    {
        F4 a = load(l + k) * gain, b = load(r + k) * gain;
        if (! stereo)
            a = (a + b) * splat(0.5f);
        store(side_[0].in + kBefore + k, a);
        if (stereo)
            store(side_[1].in + kBefore + k, b);
        most = vmax(most, vmax(vabs(a), vabs(b)));
        gain = gain + step;
    }
    if (peakOf(most) == 0.0f)
    {
        if (silent_)
        {
            const int n = channels();
            for (int rate = 0; rate < kRates; ++rate)
                std::memset(data + offsetOf(words, rate) + n * (head >> rate), 0, sizeof(int16_t) * static_cast<size_t>((kBlock >> rate) * n));
            if (head == 0)
                for (int rate = 0; rate < kRates; ++rate)
                    std::memset(data + offsetOf(words, rate) + (words >> rate), 0, sizeof(int16_t) * static_cast<size_t>(kGuard * n));
            head += kBlock;
            if (head >= capacity())
                head = 0;
            recorded = std::min(recorded + kBlock, capacity());
            return;
        }
        // Three blocks of nothing and the filters have forgotten everything before.
        silent_ = ++zeros_ >= 8;
    }
    else
    {
        silent_ = false;
        zeros_ = 0;
    }
    stereo ? writeRings<2>(character, dither, 0, slower ? kRates - 1 : 0) : writeRings<1>(character, dither, 0, slower ? kRates - 1 : 0);
    recorded = std::min(recorded + kBlock, capacity());
}

void Tape::rebuild()
{
    const int all = recorded, n = channels();
    settle();
    head = 0;
    for (int at = 0; at < all; at += kBlock)
    {
        for (int c = 0; c < n; ++c)
            for (int k = 0; k < kBlock; ++k)
            {
                // The sound that came in at + k. The last few frames' are not all there: hold the one before them.
                const int place = std::min(at + k + kLag, all - 2);
                side_[c].in[kBefore + k] = soundAt(data + n * (place - 1) + c, n);
            }
        stereo ? writeRings<2>(kClean, false, 1, kRates - 1) : writeRings<1>(kClean, false, 1, kRates - 1);
    }
    silent_ = false;
    zeros_ = 0;
}

void playPlain(const Tape& tape, const Run& run)
{
    Lane lane;
    laneOf(tape, run, lane);
    if (tape.stereo)
        playScalar<true, true>(lane, run);
    else
        playScalar<false, true>(lane, run);
}

void play(const Tape& tape, const Run& run)
{
    Lane lane;
    const bool wraps = laneOf(tape, run, lane);
#if CIRRUS_NEON
    const bool cross = run.lr != 0.0f || run.rl != 0.0f;
    if (! tape.stereo)
        wraps ? playVector<false, true, true>(lane, run) : playVector<false, false, true>(lane, run);
    else if (wraps)
        playVector<true, true, true>(lane, run);
    else if (lane.step == 65536)
        cross ? playStill<true, true>(lane, run) : playStill<true, false>(lane, run);
    else if (lane.step == -65536)
        cross ? playStill<false, true>(lane, run) : playStill<false, false>(lane, run);
    else
        cross ? playVector<true, false, true>(lane, run) : playVector<true, false, false>(lane, run);
#else
    if (tape.stereo)
        wraps ? playScalar<true, true>(lane, run) : playScalar<true, false>(lane, run);
    else
        wraps ? playScalar<false, true>(lane, run) : playScalar<false, false>(lane, run);
#endif
}

} // namespace cirrus
