// SPDX-License-Identifier: MIT
#include "spectral.h"

namespace cirrus
{

namespace
{
constexpr int kM = Spectral::kHalf; // length of the complex transform

enum Step
{
    kLoad,
    kForward, // six passes
    kPolar = kForward + 6,
    kKeep,
    kRecall,
    kWarp,
    kShift,
    kGlitch,
    kQuantize,
    kPhases,
    kComplex,
    kInverse, // six passes
    kOverlap = kInverse + 6,
    kSteps
};
// Roughly, in instructions.
constexpr int kCost[kSteps] = {8000,  7000,  7000,  7000, 7000,  7000, 5000,  24000, 5000, 4000, 30000, 26000, 2000,
                               8000,  14000, 18000, 7000, 7000,  7000, 7000,  7000,  5000, 9000};

struct Float2
{
    F4 re, im;
};
CIRRUS_INLINE Float2 times(F4 ar, F4 ai, F4 br, F4 bi) { return {ar * br - ai * bi, ar * bi + ai * br}; }
} // namespace

size_t Spectral::floatsNeeded()
{
    const size_t side = 2 * kRing + static_cast<size_t>(textureFloats()) + 2 * kHalf + kHalf; // the last: two arrays of 16 bits
    return 2 * side + kSize + 2 * (3 * kM / 2 * 2) + 6 * (kM / 4) + 4 * kM + 2 * (kHalf + 8) + 64;
}

void Spectral::init(float* memory)
{
    float* p = memory;
    auto take = [&p](size_t n) {
        float* const q = p;
        p += n;
        return q;
    };
    for (Side& c : side_)
    {
        c.analysis = take(kRing);
        c.synthesis = take(kRing);
        c.texture = take(static_cast<size_t>(textureFloats()));
        c.magnitude = take(kHalf);
        c.shown = take(kHalf);
        uint16_t* const words = reinterpret_cast<uint16_t*>(take(kHalf));
        c.phase = words;
        c.turn = words + kHalf;
    }
    window_ = take(kSize);
    cos_ = take(3 * kM);
    sin_ = take(3 * kM);
    first_ = take(6 * (kM / 4));
    ar_ = take(kM);
    ai_ = take(kM);
    br_ = take(kM);
    bi_ = take(kM);
    levelA_ = take(kHalf + 8);
    levelB_ = take(kHalf + 8);

    // The window, evened out so that its square adds up to a constant.
    for (int i = 0; i < kSize; ++i)
    {
        const double t = static_cast<double>(i) / kSize, u = 2.0 * t - 1.0;
        window_[i] = static_cast<float>(std::pow(1.0 - u * u, 1.25));
    }
    for (int i = 0; i < kSize / 2; ++i)
    {
        const float a = window_[i], b = window_[i + kSize / 2];
        const float g = 1.0f / std::sqrt(a * a + b * b);
        window_[i] = a * g;
        window_[i + kSize / 2] = b * g;
    }
    constexpr double kTurn = 6.283185307179586;
    for (int i = 0; i < 3 * kM; ++i) // a full turn is 4,096 steps, and the third harmonic needs one and a half times half of it
    {
        const double a = kTurn * i / kSize;
        cos_[i] = static_cast<float>(std::cos(a));
        sin_[i] = static_cast<float>(-std::sin(a));
    }
    for (int i = 0; i < kM / 4; ++i)
        for (int h = 0; h < 3; ++h)
        {
            first_[2 * h * (kM / 4) + i] = cos_[2 * (h + 1) * i];
            first_[(2 * h + 1) * (kM / 4) + i] = sin_[2 * (h + 1) * i];
        }
    reset();
}

void Spectral::reset()
{
    for (Side& c : side_)
    {
        std::memset(c.analysis, 0, sizeof(float) * kRing);
        std::memset(c.synthesis, 0, sizeof(float) * kRing);
        std::memset(c.texture, 0, sizeof(float) * static_cast<size_t>(textureFloats()));
        std::memset(c.magnitude, 0, sizeof(float) * kHalf);
        std::memset(c.shown, 0, sizeof(float) * kHalf);
        std::memset(c.phase, 0, sizeof(uint16_t) * kHalf);
        std::memset(c.turn, 0, sizeof(uint16_t) * kHalf);
    }
    at_ = frameAt_ = blocks_ = step_ = credit_ = 0;
    working_ = false;
    glitchKind_ = 0;
    glitchAsked_ = false;
}

int Spectral::perFrame() const
{
    int total = 0;
    for (int c : kCost)
        total += c;
    return total * sides_;
}

void Spectral::process(const float* l, const float* r, const Settings& s, Random& random, float* outL, float* outR)
{
    if (s.stereo)
    {
        std::memcpy(side_[0].analysis + at_, l, sizeof(float) * kBlock);
        std::memcpy(side_[1].analysis + at_, r, sizeof(float) * kBlock);
        std::memcpy(outL, side_[0].synthesis + at_, sizeof(float) * kBlock);
        std::memcpy(outR, side_[1].synthesis + at_, sizeof(float) * kBlock);
    }
    else
    {
        for (int k = 0; k < kBlock; k += 4)
            store(side_[0].analysis + at_ + k, (load(l + k) + load(r + k)) * splat(0.5f));
        std::memcpy(outL, side_[0].synthesis + at_, sizeof(float) * kBlock);
        std::memcpy(outR, outL, sizeof(float) * kBlock);
    }
    at_ += kBlock;
    if (at_ >= kRing)
        at_ = 0;
    glitchAsked_ = glitchAsked_ || s.glitch; // a clock tick is much shorter than the time between two spectra

    if (++blocks_ >= kHop / kBlock)
    {
        blocks_ = 0;
        while (working_) // never happens: the work is planned to end before
            unit(random);
        now_ = s;
        now_.glitch = glitchAsked_;
        glitchAsked_ = false;
        sides_ = s.stereo ? 2 : 1;
        ratio_ = semitonesToRatio(clampf(s.semitones, -48.0f, 48.0f));
        frameAt_ = at_ - kSize;
        if (frameAt_ < 0)
            frameAt_ += kRing;
        step_ = 0;
        credit_ = 0;
        working_ = true;
    }
    if (working_)
    {
        credit_ += perFrame() / (kHop / kBlock - 1) + 1;
        while (credit_ > 0 && working_)
            credit_ -= unit(random);
    }
}

int Spectral::unit(Random& random)
{
    Side& c = side_[step_ / kSteps];
    const int s = step_ % kSteps;
    int cost = kCost[s];
    const bool listens = ! now_.frozen;
    if (s == kLoad || (s >= kForward && s <= kKeep))
    {
        if (! listens)
            cost = 1;
        else if (s == kLoad)
            loadWindow(c);
        else if (s == kPolar)
            toPolar(c);
        else if (s == kKeep)
            keep(c, random);
        else
        {
            const int i = s - kForward;
            const bool even = (i & 1) == 0;
            if (i == 5)
                lastPass(br_, bi_, ar_, ai_);
            else
                pass(kM >> (2 * i), 1 << (2 * i), even ? ar_ : br_, even ? ai_ : bi_, even ? br_ : ar_, even ? bi_ : ai_);
        }
    }
    else if (s == kRecall)
        recall(c, levelA_);
    else if (s == kWarp)
        warp(levelA_, levelB_);
    else if (s == kShift)
        shift(levelB_, levelA_);
    else if (s == kGlitch)
    {
        if (now_.glitch)
            glitch(levelA_, random);
        else if (step_ < kSteps)
            glitchKind_ = static_cast<int>(random.word() >> 30);
    }
    else if (s == kQuantize)
    {
        quantize(levelA_);
        std::memcpy(c.shown, levelA_, sizeof(float) * kHalf);
    }
    else if (s == kPhases)
        setPhases(c, random);
    else if (s == kComplex)
        toComplex(c);
    else if (s == kOverlap)
        overlap(c);
    else
    {
        // The inverse is the forward transform with real and imaginary parts swapped.
        const int i = s - kInverse;
        const bool even = (i & 1) == 0;
        if (i == 5)
            lastPass(bi_, br_, ai_, ar_);
        else
            pass(kM >> (2 * i), 1 << (2 * i), even ? ai_ : bi_, even ? ar_ : br_, even ? bi_ : ai_, even ? br_ : ar_);
    }
    if (++step_ >= kSteps * sides_)
        working_ = false;
    return cost;
}

// Windows the last 4,096 frames and packs them as 2,048 complex numbers.
CIRRUS_NOINLINE void Spectral::loadWindow(const Side& c)
{
    int from = frameAt_;
    for (int i = 0; i < kSize; i += 8)
    {
        const float* x = c.analysis + from;
        const F4 a = load(x) * load(window_ + i), b = load(x + 4) * load(window_ + i + 4);
#if CIRRUS_NEON
        const float32x4x2_t t = vuzpq_f32(a.v, b.v);
        vst1q_f32(ar_ + (i >> 1), t.val[0]);
        vst1q_f32(ai_ + (i >> 1), t.val[1]);
#else
        for (int k = 0; k < 2; ++k)
        {
            ar_[(i >> 1) + k] = a.v[2 * k];
            ai_[(i >> 1) + k] = a.v[2 * k + 1];
            ar_[(i >> 1) + 2 + k] = b.v[2 * k];
            ai_[(i >> 1) + 2 + k] = b.v[2 * k + 1];
        }
#endif
        from += 8;
        if (from >= kRing)
            from = 0;
    }
}

// One radix-4 pass that also sorts, so no reordering is needed at the end.
CIRRUS_NOINLINE void Spectral::pass(int n, int stride, const float* xr, const float* xi, float* yr, float* yi) const
{
    const int m = n / 4;
    if (stride == 1)
    {
        const float* const t = first_;
        for (int p = 0; p < m; p += 4)
        {
            const F4 ar = load(xr + p), ai = load(xi + p), br = load(xr + p + m), bi = load(xi + p + m);
            const F4 cr = load(xr + p + 2 * m), ci = load(xi + p + 2 * m), dr = load(xr + p + 3 * m), di = load(xi + p + 3 * m);
            const F4 sr = ar + cr, si = ai + ci, tr = ar - cr, ti = ai - ci;
            const F4 ur = br + dr, ui = bi + di, vr = br - dr, vi = bi - di;
            const Float2 y1 = times(tr + vi, ti - vr, load(t + p), load(t + m + p));
            const Float2 y2 = times(sr - ur, si - ui, load(t + 2 * m + p), load(t + 3 * m + p));
            const Float2 y3 = times(tr - vi, ti + vr, load(t + 4 * m + p), load(t + 5 * m + p));
            storeInterleaved(yr + 4 * p, sr + ur, y1.re, y2.re, y3.re);
            storeInterleaved(yi + 4 * p, si + ui, y1.im, y2.im, y3.im);
        }
        return;
    }
    const int turn = kSize / n; // steps of the table for one p
    for (int p = 0; p < m; ++p)
    {
        const F4 w1r = splat(cos_[p * turn]), w1i = splat(sin_[p * turn]);
        const F4 w2r = splat(cos_[2 * p * turn]), w2i = splat(sin_[2 * p * turn]);
        const F4 w3r = splat(cos_[3 * p * turn]), w3i = splat(sin_[3 * p * turn]);
        const float *ar_in = xr + stride * p, *ai_in = xi + stride * p;
        float *or_out = yr + 4 * stride * p, *oi_out = yi + 4 * stride * p;
        const int jump = stride * m;
        for (int q = 0; q < stride; q += 4)
        {
            const F4 ar = load(ar_in + q), ai = load(ai_in + q);
            const F4 br = load(ar_in + jump + q), bi = load(ai_in + jump + q);
            const F4 cr = load(ar_in + 2 * jump + q), ci = load(ai_in + 2 * jump + q);
            const F4 dr = load(ar_in + 3 * jump + q), di = load(ai_in + 3 * jump + q);
            const F4 sr = ar + cr, si = ai + ci, tr = ar - cr, ti = ai - ci;
            const F4 ur = br + dr, ui = bi + di, vr = br - dr, vi = bi - di;
            const Float2 y1 = times(tr + vi, ti - vr, w1r, w1i);
            const Float2 y2 = times(sr - ur, si - ui, w2r, w2i);
            const Float2 y3 = times(tr - vi, ti + vr, w3r, w3i);
            store(or_out + q, sr + ur);
            store(oi_out + q, si + ui);
            store(or_out + stride + q, y1.re);
            store(oi_out + stride + q, y1.im);
            store(or_out + 2 * stride + q, y2.re);
            store(oi_out + 2 * stride + q, y2.im);
            store(or_out + 3 * stride + q, y3.re);
            store(oi_out + 3 * stride + q, y3.im);
        }
    }
}

CIRRUS_NOINLINE void Spectral::lastPass(const float* xr, const float* xi, float* yr, float* yi) const
{
    constexpr int s = kM / 2;
    for (int q = 0; q < s; q += 4)
    {
        const F4 ar = load(xr + q), ai = load(xi + q), br = load(xr + s + q), bi = load(xi + s + q);
        store(yr + q, ar + br);
        store(yi + q, ai + bi);
        store(yr + s + q, ar - br);
        store(yi + s + q, ai - bi);
    }
}

namespace
{
// Length and angle (65,536 to the turn) of four complex numbers.
CIRRUS_INLINE void polar(F4 x, F4 y, float* magnitude, uint32_t* angle)
{
    static constexpr float k[5] = {0.159133669f, -0.0525696433f, 0.0286732583f, -0.0135530776f, 0.00331761408f};
#if CIRRUS_NEON
    const float32x4_t ax = vabsq_f32(x.v), ay = vabsq_f32(y.v);
    const float32x4_t big = vaddq_f32(vmaxq_f32(ax, ay), vdupq_n_f32(1e-18f)), small = vminq_f32(ax, ay);
    float32x4_t inverse = vrecpeq_f32(big);
    inverse = vmulq_f32(inverse, vrecpsq_f32(big, inverse));
    inverse = vmulq_f32(inverse, vrecpsq_f32(big, inverse));
    const float32x4_t t = vmulq_f32(small, inverse), t2 = vmulq_f32(t, t);
    float32x4_t p = vdupq_n_f32(k[4]);
    for (int i = 3; i >= 0; --i)
        p = vaddq_f32(vdupq_n_f32(k[i]), vmulq_f32(p, t2));
    // The angle in the first eighth, then unfolded with integers.
    int32x4_t a = vcvtq_s32_f32(vmulq_f32(vmulq_f32(p, t), vdupq_n_f32(65536.0f)));
    const uint32x4_t steep = vcgtq_u32(vreinterpretq_u32_f32(ay), vreinterpretq_u32_f32(ax));
    a = vbslq_s32(steep, vsubq_s32(vdupq_n_s32(16384), a), a);
    const uint32x4_t left = vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_f32(x.v), 31));
    a = vbslq_s32(left, vsubq_s32(vdupq_n_s32(32768), a), a);
    const int32x4_t down = vshrq_n_s32(vreinterpretq_s32_f32(y.v), 31);
    a = vsubq_s32(veorq_s32(a, down), down);
    vst1q_u32(angle, vandq_u32(vreinterpretq_u32_s32(a), vdupq_n_u32(0xffff)));
    // big * sqrt(1 + t^2)
    const float32x4_t s = vaddq_f32(vdupq_n_f32(1.0f), t2);
    float32x4_t root = vrsqrteq_f32(s);
    root = vmulq_f32(root, vrsqrtsq_f32(vmulq_f32(s, root), root));
    root = vmulq_f32(root, vrsqrtsq_f32(vmulq_f32(s, root), root));
    vst1q_f32(magnitude, vmulq_f32(big, vmulq_f32(s, root)));
#else
    for (int i = 0; i < 4; ++i)
    {
        const float ax = std::fabs(x.v[i]), ay = std::fabs(y.v[i]);
        const float big = std::max(ax, ay) + 1e-18f, t = std::min(ax, ay) / big, t2 = t * t;
        const float p = k[0] + t2 * (k[1] + t2 * (k[2] + t2 * (k[3] + t2 * k[4])));
        int a = static_cast<int>(p * t * 65536.0f);
        if (ay > ax)
            a = 16384 - a;
        if (x.v[i] < 0.0f)
            a = 32768 - a;
        if (y.v[i] < 0.0f)
            a = -a;
        angle[i] = static_cast<uint32_t>(a) & 0xffff;
        magnitude[i] = big * std::sqrt(1.0f + t2);
    }
#endif
}

// Sines of four angles, 65,536 to the turn.
CIRRUS_INLINE F4 sines(const uint32_t* angle, uint32_t ahead)
{
    static constexpr float k[4] = {1.5707903f, -0.6458921f, 0.0794343f, -0.0043330f}; // of a quarter turn
#if CIRRUS_NEON
    int32x4_t a = vreinterpretq_s32_u32(vshlq_n_u32(vaddq_u32(vld1q_u32(angle), vdupq_n_u32(ahead)), 16));
    // Beyond a quarter turn either way, mirror.
    const int32x4_t outside = vshrq_n_s32(veorq_s32(a, vshlq_n_s32(a, 1)), 31);
    const int32x4_t mirrored = vreinterpretq_s32_u32(vsubq_u32(vdupq_n_u32(0x80000000u), vreinterpretq_u32_s32(a)));
    a = vbslq_s32(vreinterpretq_u32_s32(outside), mirrored, a);
    const float32x4_t t = vcvtq_n_f32_s32(a, 30), t2 = vmulq_f32(t, t); // -1 .. 1 for a quarter turn either way
    float32x4_t p = vaddq_f32(vdupq_n_f32(k[2]), vmulq_f32(vdupq_n_f32(k[3]), t2));
    p = vaddq_f32(vdupq_n_f32(k[1]), vmulq_f32(p, t2));
    p = vaddq_f32(vdupq_n_f32(k[0]), vmulq_f32(p, t2));
    return {vmulq_f32(p, t)};
#else
    F4 r;
    for (int i = 0; i < 4; ++i)
    {
        int32_t a = static_cast<int32_t>((angle[i] + ahead) << 16);
        if ((a ^ static_cast<int32_t>(static_cast<uint32_t>(a) << 1)) < 0)
            a = static_cast<int32_t>(0x80000000u - static_cast<uint32_t>(a));
        const float t = static_cast<float>(a) * (1.0f / 1073741824.0f), t2 = t * t;
        r.v[i] = t * (k[0] + t2 * (k[1] + t2 * (k[2] + t2 * k[3])));
    }
    return r;
#endif
}

struct Random4
{
    uint32_t s[4];
    explicit Random4(Random& r)
    {
        for (uint32_t& x : s)
            x = r.word();
    }
    void next(uint32_t* out)
    {
#if CIRRUS_NEON
        uint32x4_t v = vld1q_u32(s);
        v = vaddq_u32(vmulq_u32(v, vdupq_n_u32(1664525u)), vdupq_n_u32(1013904223u));
        vst1q_u32(s, v);
        vst1q_u32(out, vshrq_n_u32(v, 16));
#else
        for (int i = 0; i < 4; ++i)
        {
            s[i] = s[i] * 1664525u + 1013904223u;
            out[i] = s[i] >> 16;
        }
#endif
    }
};
} // namespace

// Separates the packed transform into the real signal's partials and turns them into level and phase.
CIRRUS_NOINLINE void Spectral::toPolar(Side& c)
{
    const F4 half = splat(0.5f);
    c.magnitude[0] = 0.0f;
    for (int k = 1; k < kBins; k += 4)
    {
        const F4 ar = load(ar_ + k), ai = load(ai_ + k);
        const F4 br = reverse(load(ar_ + kM - k - 3)), bi = reverse(load(ai_ + kM - k - 3));
        const F4 er = (ar + br) * half, ei = (ai - bi) * half;
        const F4 dr = (ai + bi) * half, di = (br - ar) * half; // -i (A - B*) / 2
        const F4 wr = load(cos_ + k), wi = load(sin_ + k);
        const Float2 o = times(dr, di, wr, wi);
        float magnitude[4];
        uint32_t angle[4];
        polar(er + o.re, ei + o.im, magnitude, angle);
        const int n = std::min(4, kBins - k);
        for (int i = 0; i < n; ++i)
        {
            c.magnitude[k + i] = magnitude[i];
            c.turn[k + i] = static_cast<uint16_t>(angle[i] - c.phase[k + i]);
            c.phase[k + i] = static_cast<uint16_t>(angle[i]);
        }
    }
}

namespace
{
struct Place2
{
    int first, second;
    float mix;
};
inline Place2 textureAt(float position)
{
    const float at = clamp01(position) * static_cast<float>(Spectral::kTextures - 1);
    const int i = std::min(static_cast<int>(at), Spectral::kTextures - 2);
    return {i, i + 1, at - static_cast<float>(i)};
}
} // namespace

CIRRUS_NOINLINE void Spectral::keep(Side& c, Random& random)
{
    const Place2 t = textureAt(now_.position);
    float* const a = c.texture + t.first * kHalf;
    float* const b = c.texture + t.second * kHalf;
    float ga = 1.0f - t.mix, gb = t.mix;
    const float refresh = 0.01f + 0.99f * now_.density;
    if (refresh >= 0.5f)
    {
        const float f = 2.0f * (refresh - 0.5f);
        float oldA, oldB, newA, newB;
        if (f < 0.5f)
        {
            newA = ga * (1.0f - f);
            newB = gb * (1.0f - f);
            oldA = 1.0f - newA;
            oldB = 1.0f - newB;
        }
        else
        {
            const float u = (f - 0.5f) * 0.7f + 0.5f;
            const float g = (u - 0.5f) * (u - 0.5f) * 2.0f + 0.5f;
            newA = ga * g;
            newB = gb * g;
            oldA = 1.0f - ga * (1.0f - u);
            oldB = 1.0f - gb * (1.0f - u);
        }
        const F4 oa = splat(oldA), ob = splat(oldB), na = splat(newA), nb = splat(newB);
        for (int i = 0; i < kBins; i += 4)
        {
            const F4 x = load(c.magnitude + i);
            store(a + i, load(a + i) * oa + x * na);
            store(b + i, load(b + i) * ob + x * nb);
        }
        return;
    }
    // Only some partials, picked at random, are renewed.
    const float f = 2.0f * refresh;
    const uint32_t limit = static_cast<uint32_t>(f * f * 65535.0f);
    Random4 dice(random);
    for (int i = 0; i < kBins; i += 4)
    {
        uint32_t d[4];
        dice.next(d);
        for (int k = 0; k < 4; ++k)
            if (d[k] <= limit)
            {
                const float x = c.magnitude[i + k];
                a[i + k] += (x - a[i + k]) * ga;
                b[i + k] += (x - b[i + k]) * gb;
            }
    }
}

CIRRUS_NOINLINE void Spectral::recall(const Side& c, float* out) const
{
    const Place2 t = textureAt(now_.position);
    const float* const a = c.texture + t.first * kHalf;
    const float* const b = c.texture + t.second * kHalf;
    const F4 m = splat(t.mix);
    for (int i = 0; i < kHalf; i += 4)
    {
        const F4 x = load(a + i);
        store(out + i, x + (load(b + i) - x) * m);
    }
}

CIRRUS_NOINLINE void Spectral::warp(const float* in, float* out) const
{
    static constexpr float kCurve[6][4] = {{10.5882f, -14.8824f, 5.29412f, 0.0f},  {-7.3333f, 9.0f, -1.79167f, 0.125f},
                                           {0.0f, 0.0f, 1.0f, 0.0f},               {0.0f, 0.5f, 0.5f, 0.0f},
                                           {-7.3333f, 9.5f, -2.416667f, 0.25f},    {-7.3333f, 9.5f, -2.416667f, 0.25f}};
    const float knob = now_.size - 0.5f;
    const float amount = 4.0f * (4.0f * knob * knob * knob + 0.5f);
    if (std::fabs(amount - 2.0f) < 0.0005f)
    {
        std::memcpy(out, in, sizeof(float) * kHalf);
        return;
    }
    const int i0 = std::min(static_cast<int>(amount), 4);
    const float mix = amount - static_cast<float>(i0);
    float k[4];
    for (int i = 0; i < 4; ++i)
        k[i] = crossfade(kCurve[i0][i], kCurve[i0 + 1][i], mix) * static_cast<float>(kBins);
    out[0] = 0.0f;
    float f = 0.0f;
    for (int i = 1; i < kBins; ++i)
    {
        f += 1.0f / static_cast<float>(kBins);
        const float at = clampf(k[3] + f * (k[2] + f * (k[1] + f * k[0])), 0.0f, static_cast<float>(kBins - 2));
        const int whole = static_cast<int>(at);
        out[i] = in[whole] + (in[whole + 1] - in[whole]) * (at - static_cast<float>(whole));
    }
    for (int i = kBins; i < kHalf; ++i)
        out[i] = 0.0f;
}

CIRRUS_NOINLINE void Spectral::shift(const float* in, float* out) const
{
    if (ratio_ == 1.0f)
    {
        std::memcpy(out, in, sizeof(float) * kHalf);
        return;
    }
    std::memset(out, 0, sizeof(float) * kHalf);
    float at = 1.0f;
    if (ratio_ > 1.0f)
    {
        const float step = 1.0f / ratio_;
        for (int i = 1; i < kBins; ++i, at += step)
        {
            const int whole = static_cast<int>(at);
            out[i] = in[whole] + (in[whole + 1] - in[whole]) * (at - static_cast<float>(whole));
        }
        return;
    }
    for (int i = 1; i < kBins; ++i, at += ratio_)
    {
        const int whole = static_cast<int>(at);
        const float f = at - static_cast<float>(whole);
        out[whole] += (1.0f - f) * in[i];
        out[whole + 1] += f * in[i];
    }
}

CIRRUS_NOINLINE void Spectral::glitch(float* x, Random& random) const
{
    if (glitchKind_ == 0) // hold some partials over their neighbours
    {
        float held = 0.0f;
        for (int i = 0; i < kBins; ++i)
        {
            if ((random.word() >> 28) == 0)
                held = x[i];
            x[i] = held;
            held = std::min(held * 1.01f, 1e4f);
        }
    }
    else if (glitchKind_ == 1) // up, folding over at the top
    {
        const float factor = 1.0f + static_cast<float>(random.word() >> 29) * 0.25f;
        float at = 0.0f;
        for (int i = 0; i < kBins; ++i)
        {
            at += factor;
            if (at >= static_cast<float>(kBins))
                at = 0.0f;
            x[i] = x[static_cast<int>(at)];
        }
    }
    else if (glitchKind_ == 2) // the strongest partial goes, the next one takes over
    {
        *std::max_element(x, x + kBins) = 0.0f;
        *std::max_element(x, x + kBins) *= 8.0f;
    }
    else // some partials leap up, the higher the more
        for (int i = 0; i < kBins; ++i)
            if ((random.word() >> 28) == 0)
                x[i] *= static_cast<float>(i) / 16.0f;
}

CIRRUS_NOINLINE void Spectral::quantize(float* x) const
{
    const float texture = now_.texture;
    if (texture <= 0.48f)
    {
        const float a = texture * 2.0f;
        const float down = 32768.0f * 0.5f * semitonesToRatio(-108.0f * (1.0f - a * a)) / static_cast<float>(kSize);
        const float up = 1.0f / down;
        for (int i = 0; i < kBins; i += 4)
        {
#if CIRRUS_NEON
            const int32x4_t w = vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(x + i), down));
            vst1q_f32(x + i, vmulq_n_f32(vcvtq_f32_s32(w), up));
#else
            for (int k = i; k < i + 4; ++k)
                x[k] = up * static_cast<float>(static_cast<int32_t>(std::min(down * x[k], 2e9f)));
#endif
        }
    }
    else if (texture >= 0.52f)
    {
        F4 most = splat(0.0f);
        for (int i = 0; i < kBins; i += 4)
            most = vmax(most, load(x + i));
        const float norm = peakOf(most);
        const F4 inverse = splat(1.0f / (norm + 1e-9f)), n = splat(norm), m = splat((texture - 0.52f) * 2.0f);
        const F4 one = splat(1.0f), four = splat(4.0f);
        for (int i = 0; i < kBins; i += 4)
        {
            const F4 v = load(x + i) * inverse, u = one - v;
            const F4 bent = four * v * u * u * u;
            store(x + i, (v + (bent - v) * m) * n);
        }
    }
}

CIRRUS_NOINLINE void Spectral::setPhases(Side& c, Random& random)
{
    float r = now_.density - 0.5f;
    r = clamp01(r * r * 4.2f - 0.05f);
    r = clamp01((r - 0.05f) * 1.06f);
    const int32_t amount = static_cast<int32_t>(r * r * 32768.0f);
    uint32_t* const angle = reinterpret_cast<uint32_t*>(levelB_);
    Random4 dice(random);
    for (int i = 0; i < kBins; i += 4)
    {
        uint32_t d[4] = {32768, 32768, 32768, 32768};
        if (amount > 0)
            dice.next(d);
        for (int k = 0; k < 4; ++k)
        {
            const int at = i + k;
            const int32_t away = ((static_cast<int32_t>(d[k]) - 32768) * amount) >> 14;
            angle[at] = (static_cast<uint32_t>(c.phase[at]) + static_cast<uint32_t>(away)) & 0xffff;
            c.phase[at] = static_cast<uint16_t>(
                c.phase[at] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<float>(c.turn[at]) * ratio_)));
        }
    }
}

// Levels and phases to the packed transform of a real signal.
CIRRUS_NOINLINE void Spectral::toComplex(const Side&)
{
    const uint32_t* const angle = reinterpret_cast<const uint32_t*>(levelB_);
    for (int i = 0; i < kBins; i += 4)
    {
        const F4 m = load(levelA_ + i);
        store(br_ + i, m * sines(angle + i, 16384));
        store(bi_ + i, m * sines(angle + i, 0));
    }
    for (int i = kBins; i < kM; ++i)
        br_[i] = bi_[i] = 0.0f;
    br_[0] = bi_[0] = 0.0f;
    ar_[0] = ai_[0] = 0.0f;
    const F4 half = splat(0.5f);
    for (int k = 1; k < kM; k += 4)
    {
        const int back = kM - k - 3;
        F4 yr, yi;
        if (back >= 0)
        {
            yr = reverse(load(br_ + back));
            yi = reverse(load(bi_ + back));
        }
        else
        {
            float r[4] = {}, m[4] = {};
            for (int i = 0; i < 4 && kM - k - i >= 0; ++i)
            {
                r[i] = br_[kM - k - i];
                m[i] = bi_[kM - k - i];
            }
            yr = load(r);
            yi = load(m);
        }
        if (k + 4 > kM)
        {
            // The last three: one group that must not write past the end.
            float xr[4] = {}, xi[4] = {}, r[4], i4[4];
            float cr[4] = {}, ci[4] = {};
            for (int i = 0; k + i < kM; ++i)
            {
                xr[i] = br_[k + i];
                xi[i] = bi_[k + i];
                cr[i] = cos_[k + i];
                ci[i] = sin_[k + i];
            }
            const F4 er = (load(xr) + yr) * half, ei = (load(xi) - yi) * half;
            const F4 dr = (load(xr) - yr) * half, di = (load(xi) + yi) * half;
            const Float2 o = times(dr, di, load(cr), splat(0.0f) - load(ci));
            store(r, er - o.im);
            store(i4, ei + o.re);
            for (int i = 0; k + i < kM; ++i)
            {
                ar_[k + i] = r[i];
                ai_[k + i] = i4[i];
            }
            break;
        }
        const F4 xr = load(br_ + k), xi = load(bi_ + k);
        const F4 er = (xr + yr) * half, ei = (xi - yi) * half;
        const F4 dr = (xr - yr) * half, di = (xi + yi) * half;
        const Float2 o = times(dr, di, load(cos_ + k), splat(0.0f) - load(sin_ + k));
        store(ar_ + k, er - o.im); // even + i odd
        store(ai_ + k, ei + o.re);
    }
}

CIRRUS_NOINLINE void Spectral::overlap(const Side& c)
{
    const F4 level = splat(1.0f / static_cast<float>(2 * kM)); // undoes the transform's gain and the four windows' sum
    int to = frameAt_;
    for (int i = 0; i < kSize; i += 8)
    {
        const F4 re = load(ar_ + (i >> 1)), im = load(ai_ + (i >> 1));
        F4 a, b;
#if CIRRUS_NEON
        const float32x4x2_t t = vzipq_f32(re.v, im.v);
        a.v = t.val[0];
        b.v = t.val[1];
#else
        for (int k = 0; k < 2; ++k)
        {
            a.v[2 * k] = re.v[k];
            a.v[2 * k + 1] = im.v[k];
            b.v[2 * k] = re.v[2 + k];
            b.v[2 * k + 1] = im.v[2 + k];
        }
#endif
        a = a * load(window_ + i) * level;
        b = b * load(window_ + i + 4) * level;
        float* const y = c.synthesis + to;
        if (i < kSize - kHop)
        {
            a = a + load(y);
            b = b + load(y + 4);
        }
        store(y, a);
        store(y + 4, b);
        to += 8;
        if (to >= kRing)
            to = 0;
    }
}

} // namespace cirrus
