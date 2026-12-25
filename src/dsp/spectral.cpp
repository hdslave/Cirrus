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
    kTurn,
    kLead,
    kPhases,
    kForm,
    kPack,
    kInverse, // six passes
    kOverlap = kInverse + 6,
    kEnd
};
// Into how many parts each step is cut, and what one of them costs, in instructions. Where that depends on the settings,
// plan() has the figure.
struct Share
{
    int parts, cost;
};
constexpr Share kShares[kEnd] = {{4, 3050}, {4, 2320}, {4, 2990}, {4, 2200}, {4, 2000}, {2, 3700}, {2, 2500}, {16, 2790},
                                 {4, 2190}, {2, 2430}, {8, 2410}, {8, 1970}, {16, 4100}, {4, 510}, {4, 2450}, {4, 1600}, {4, 1200}, {8, 2970},
                                 {16, 1920}, {4, 2320}, {4, 2990}, {4, 2200}, {4, 2000}, {2, 3700}, {2, 2500}, {8, 1960}};

struct Float2
{
    F4 re, im;
};
CIRRUS_INLINE Float2 times(F4 ar, F4 ai, F4 br, F4 bi) { return {ar * br - ai * bi, ar * bi + ai * br}; }

// Four dice are thrown side by side, all by the same rule. Started one throw apart they would show the same numbers one
// after the other, and the next frame would show them again: this puts each somewhere else.
uint32_t farFrom(uint32_t x)
{
    x = (x ^ x >> 16) * 0x85ebca6bu;
    x = (x ^ x >> 13) * 0xc2b2ae35u;
    return x ^ x >> 16;
}

// How far DENSITY, away from the middle, throws the phases about.
int32_t scatterOf(float density)
{
    float r = density - 0.5f;
    r = clamp01(r * r * 4.2f - 0.05f);
    r = clamp01((r - 0.05f) * 1.06f);
    return static_cast<int32_t>(r * r * 32768.0f);
}
} // namespace

size_t Spectral::floatsNeeded()
{
    const size_t side = 2 * kRing + static_cast<size_t>(textureFloats()) + 2 * kHalf + 3 * kHalf / 2; // the last: three arrays of 16 bits
    return 2 * side + kSize + 2 * (3 * kM / 2 * 2) + 6 * (kM / 4) + kLater + 4 * kM + 2 * (kHalf + 8) + 64;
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
        uint16_t* const words = reinterpret_cast<uint16_t*>(take(3 * kHalf / 2));
        c.phase = words;
        c.turn = words + kHalf;
        c.own = words + 2 * kHalf;
    }
    window_ = take(kSize);
    cos_ = take(3 * kM);
    sin_ = take(3 * kM);
    first_ = take(6 * (kM / 4));
    later_ = take(kLater);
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
    // The other passes' factors in the order they are used, so that they come from few cache lines.
    float* w = later_;
    for (int n = kM / 4; n >= 8; n /= 4)
        for (int i = 0; i < n / 4; ++i)
            for (int h = 1; h <= 3; ++h)
            {
                *w++ = cos_[h * i * (kSize / n)];
                *w++ = sin_[h * i * (kSize / n)];
            }
    reset();
}

void Spectral::reset()
{
    for (auto& blank : blank_)
        blank.store(kAllBlank, std::memory_order_release);
    at_ = frameAt_ = blocks_ = credit_ = begun_ = frames_ = 0;
    working_ = false;
    side_[0].loudest = side_[1].loudest = 0.0f;
    random_.state = 0x51ec7a1u;
    glitchKind_ = 0;
    glitchAsked_ = false;
}

void Spectral::process(const float* l, const float* r, const Settings& s, float* outL, float* outR)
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
    if (begun_ < kBegun)
    {
        // Nothing is ready yet, and the first sound comes in softly, or its edge would fill the whole spectrum.
        std::memset(outL, 0, sizeof(float) * kBlock);
        std::memset(outR, 0, sizeof(float) * kBlock);
        constexpr int kFadeIn = 8;
        for (Side& c : side_)
            for (int k = 0; k < kBlock && begun_ < kFadeIn; ++k)
                c.analysis[at_ + k] *= smoothStep(static_cast<float>(begun_ * kBlock + k) * (1.0f / (kFadeIn * kBlock)));
        ++begun_;
    }
    at_ += kBlock;
    if (at_ >= kRing)
        at_ = 0;
    glitchAsked_ = glitchAsked_ || s.glitch; // a clock tick is much shorter than the time between two spectra

    if (++blocks_ >= kHop / kBlock)
    {
        blocks_ = 0;
        now_ = s;
        now_.glitch = glitchAsked_;
        glitchAsked_ = false;
        plan();
    }
    if (working_)
    {
        // The last of these blocks finishes what is left.
        for (credit_ += each_; credit_ > 0 && working_;)
            piece();
    }
}

// What this frame needs, and how much of it to do in each block.
void Spectral::plan()
{
    static_assert(kEnd == kSteps, "a plan has room for every step");
    ratio_ = semitonesToRatio(clampf(now_.semitones, -48.0f, 48.0f));
    frameAt_ = at_ - kSize;
    if (frameAt_ < 0)
        frameAt_ += kRing;

    // The warp: at 0.5 it leaves everything where it is.
    static constexpr float kCurve[6][4] = {{10.5882f, -14.8824f, 5.29412f, 0.0f},  {-7.3333f, 9.0f, -1.79167f, 0.125f},
                                           {0.0f, 0.0f, 1.0f, 0.0f},               {0.0f, 0.5f, 0.5f, 0.0f},
                                           {-7.3333f, 9.5f, -2.416667f, 0.25f},    {-7.3333f, 9.5f, -2.416667f, 0.25f}};
    const float knob = now_.size - 0.5f;
    const float amount = 4.0f * (4.0f * knob * knob * knob + 0.5f);
    warps_ = std::fabs(amount - 2.0f) >= 0.0005f;
    const int i0 = std::min(static_cast<int>(amount), 4);
    for (int i = 0; i < 4; ++i)
        curve_[i] = crossfade(kCurve[i0][i], kCurve[i0 + 1][i], amount - static_cast<float>(i0)) * static_cast<float>(kBins);
    shifts_ = ratio_ != 1.0f;
    level_ = warps_ && ! shifts_ ? levelB_ : levelA_;
    angle_ = level_ == levelA_ ? levelB_ : levelA_;

    if (! now_.glitch)
        glitchKind_ = static_cast<int>(random_.word() >> 30);
    for (uint32_t& x : dice_)
        x = farFrom(random_.word());
    scatter_ = scatterOf(now_.density);
    const bool moves = warps_ || shifts_, turns = now_.frozen ? moves || scatter_ == 0 : moves && frames_ > 0;
    int all = 0;
    for (int i = 0; i < kEnd; ++i)
    {
        parts_[i] = kShares[i].parts;
        cost_[i] = kShares[i].cost;
        if ((now_.frozen && i <= kKeep) || (i == kWarp && ! warps_) || (i == kShift && ! shifts_) || (i == kGlitch && ! now_.glitch) ||
            ((i == kTurn || i == kLead) && ! turns))
            parts_[i] = 0;
    }
    if (now_.density < 0.495f)
        cost_[kKeep] = 3060; // by chance
    if (ratio_ < 1.0f)
        cost_[kShift] = 5280;
    if (now_.texture <= 0.48f || now_.texture >= 0.52f)
        cost_[kQuantize] = now_.texture < 0.5f ? 2400 : 3060;
    if (warps_)
        cost_[kTurn] = 4000;
    cost_[kPhases] += (scatter_ > 0 ? 850 : 0) + (now_.frozen ? 400 : 0);
    if (glitchKind_ == 2)
        parts_[kGlitch] = std::min(parts_[kGlitch], 2);
    for (int i = 0; i < kEnd; ++i)
        all += parts_[i] * cost_[i];
    sides_ = now_.stereo ? 2 : 1;
    each_ = all * sides_ / (kHop / kBlock) + 1;
    credit_ = 0;
    frames_ = std::min(frames_ + 1, 5);
    if (frames_ == 1)
        for (Side& c : side_)
        {
            std::memset(c.phase, 0, sizeof(uint16_t) * kHalf);
            if (blank(static_cast<int>(&c - side_)) == kAllBlank)
            {
                std::memset(c.turn, 0, sizeof(uint16_t) * kHalf);
                std::memset(c.own, 0, sizeof(uint16_t) * kHalf);
            }
            else // They came with a recording. It begins spread over the window: all together they would crack.
                for (int i = 0; i < kHalf; ++i)
                    c.own[i] = static_cast<uint16_t>(16 * i * i);
        }
    sideNow_ = step_ = part_ = 0;
    working_ = true;
}

void Spectral::piece()
{
    while (part_ >= parts_[step_])
    {
        part_ = 0;
        if (++step_ < kEnd)
            continue;
        step_ = 0;
        if (++sideNow_ >= sides_)
        {
            working_ = false;
            return;
        }
    }
    credit_ -= cost_[step_];
    work(side_[sideNow_], step_, part_, parts_[step_]);
    ++part_;
}

void Spectral::work(Side& c, int step, int part, int parts)
{
    const int from = part * kSize / parts, to = (part + 1) * kSize / parts; // of the window
    // Of the partials: kHalf of them in groups of four.
    const int low = from / 2 & ~3, high = std::min(to / 2 & ~3, kBins);
    // What is recalled goes where the first step that changes it expects it.
    float* const recalled = warps_ || ! shifts_ ? levelA_ : levelB_;
    switch (step)
    {
    case kLoad:
        static_assert(kShares[kLoad].parts * kHop == kSize, "what came before the first sound is left out by whole parts");
        if (to > kSize - frames_ * kHop)
            loadWindow(c, from, to);
        else
        {
            std::memset(ar_ + from / 2, 0, sizeof(float) * static_cast<size_t>(to - from) / 2);
            std::memset(ai_ + from / 2, 0, sizeof(float) * static_cast<size_t>(to - from) / 2);
        }
        break;
    case kPolar: toPolar(c, low, high); break;
    case kKeep:
        if (part == 0)
            readyTextures(c);
        keep(c, low, high);
        break;
    case kRecall:
        if (part == 0)
            readyTextures(c);
        recall(c, recalled, part * kHalf / parts, (part + 1) * kHalf / parts);
        break;
    case kWarp: warp(levelA_, levelB_, low, high); break;
    case kShift: shift(levelB_, levelA_, low, high); break;
    case kGlitch: glitch(level_, part, low, high); break;
    case kQuantize: quantize(c, level_, low, high); break;
    case kTurn: turnOn(c, part * kTuned / parts, (part + 1) * kTuned / parts); break;
    case kLead: lead(c, part * kTuned / parts, (part + 1) * kTuned / parts); break;
    case kPhases: setPhases(c, low, high); break;
    case kForm: toComplex(low, high); break;
    case kPack: toPacked(part * kM / parts, (part + 1) * kM / parts); break;
    case kOverlap: overlap(c, from, to); break;
    default:
    {
        // The inverse is the forward transform with real and imaginary parts swapped.
        const bool inverse = step >= kInverse;
        const int i = step - (inverse ? kInverse : kForward);
        float *ar = inverse ? ai_ : ar_, *ai = inverse ? ar_ : ai_, *br = inverse ? bi_ : br_, *bi = inverse ? br_ : bi_;
        if (i & 1)
        {
            std::swap(ar, br);
            std::swap(ai, bi);
        }
        const int n = kM >> (2 * i), m = n / 4;
        if (i == 5)
            lastPass(ar, ai, br, bi, part * (kM / 2) / parts, (part + 1) * (kM / 2) / parts);
        else
            pass(n, 1 << (2 * i), ar, ai, br, bi, part * m / parts, (part + 1) * m / parts);
    }
    }
}

// Windows the last 4,096 frames and packs them as 2,048 complex numbers.
CIRRUS_NOINLINE void Spectral::loadWindow(const Side& c, int from, int to)
{
    int at = (frameAt_ + from) % kRing;
    for (int i = from; i < to; i += 8)
    {
        const float* x = c.analysis + at;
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
        at += 8;
        if (at >= kRing)
            at = 0;
    }
}

// One radix-4 pass that also sorts, so no reordering is needed at the end.
CIRRUS_NOINLINE void Spectral::pass(int n, int stride, const float* xr, const float* xi, float* yr, float* yi, int from, int to) const
{
    const int m = n / 4;
    if (stride == 1)
    {
        const float* const t = first_;
        for (int p = from; p < to; p += 4)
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
    // The passes before this one took kM / 16 + kM / 64 ... places of six factors.
    const float* w = later_ + 6 * ((kM / 4 - n) / 3 + from);
    for (int p = from; p < to; ++p, w += 6)
    {
        const F4 w1r = splat(w[0]), w1i = splat(w[1]), w2r = splat(w[2]), w2i = splat(w[3]), w3r = splat(w[4]), w3i = splat(w[5]);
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

CIRRUS_NOINLINE void Spectral::lastPass(const float* xr, const float* xi, float* yr, float* yi, int from, int to) const
{
    constexpr int s = kM / 2;
    for (int q = from; q < to; q += 4)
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
// Length and angle (65,536 to the turn) of four complex numbers, and how far the angle is from the one before.
CIRRUS_INLINE void polar(F4 x, F4 y, float* magnitude, uint16_t* phase, uint16_t* turned)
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
    const uint16x4_t angle = vmovn_u32(vreinterpretq_u32_s32(a));
    vst1_u16(turned, vsub_u16(angle, vld1_u16(phase)));
    vst1_u16(phase, angle);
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
        turned[i] = static_cast<uint16_t>(static_cast<uint32_t>(a) - phase[i]);
        phase[i] = static_cast<uint16_t>(a);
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

#if CIRRUS_NEON
CIRRUS_INLINE uint32x4_t nextDice(uint32x4_t v) { return vaddq_u32(vmulq_u32(v, vdupq_n_u32(1664525u)), vdupq_n_u32(1013904223u)); }
#else
CIRRUS_INLINE uint32_t nextDie(uint32_t& s)
{
    s = s * 1664525u + 1013904223u;
    return s;
}
#endif
} // namespace

// Separates the packed transform into the real signal's partials and turns them into level and phase.
CIRRUS_NOINLINE void Spectral::toPolar(Side& c, int from, int to)
{
    const F4 half = splat(0.5f);
    for (int k = from + 1; k < to; k += 4)
    {
        const F4 ar = load(ar_ + k), ai = load(ai_ + k);
        const F4 br = reverse(load(ar_ + kM - k - 3)), bi = reverse(load(ai_ + kM - k - 3));
        const F4 er = (ar + br) * half, ei = (ai - bi) * half;
        const F4 dr = (ai + bi) * half, di = (br - ar) * half; // -i (A - B*) / 2
        const F4 wr = load(cos_ + k), wi = load(sin_ + k);
        const Float2 o = times(dr, di, wr, wi);
        polar(er + o.re, ei + o.im, c.magnitude + k, c.phase + k, c.turn + k);
    }
    if (from == 0)
        c.magnitude[0] = 0.0f;
    if (to == kBins) // the last group reaches one past the end
    {
        c.magnitude[kBins] = 0.0f;
        c.phase[kBins] = c.turn[kBins] = 0;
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

// Wipes the two textures that this frame uses, if they are blank.
void Spectral::readyTextures(Side& c)
{
    std::atomic<uint32_t>& blank = blank_[&c - side_];
    const uint32_t bits = blank.load(std::memory_order_relaxed);
    if (bits == 0)
        return;
    const Place2 t = textureAt(now_.position);
    for (const int i : {t.first, t.second})
        if (bits >> i & 1)
            std::memset(c.texture + i * kHalf, 0, sizeof(float) * kHalf);
    blank.store(bits & ~(1u << t.first | 1u << t.second), std::memory_order_release);
}

CIRRUS_NOINLINE void Spectral::keep(Side& c, int from, int to)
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
        for (int i = from; i < to; i += 4)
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
#if CIRRUS_NEON
    uint32x4_t dice = vld1q_u32(dice_);
    const uint32x4_t most = vdupq_n_u32(limit);
    const float32x4_t na = vdupq_n_f32(ga), nb = vdupq_n_f32(gb);
    for (int i = from; i < to; i += 4)
    {
        dice = nextDice(dice);
        const uint32x4_t renew = vcleq_u32(vshrq_n_u32(dice, 16), most);
        const float32x4_t x = vld1q_f32(c.magnitude + i), oldA = vld1q_f32(a + i), oldB = vld1q_f32(b + i);
        vst1q_f32(a + i, vbslq_f32(renew, vaddq_f32(oldA, vmulq_f32(vsubq_f32(x, oldA), na)), oldA));
        vst1q_f32(b + i, vbslq_f32(renew, vaddq_f32(oldB, vmulq_f32(vsubq_f32(x, oldB), nb)), oldB));
    }
    vst1q_u32(dice_, dice);
#else
    for (int i = from; i < to; ++i)
        if ((nextDie(dice_[i & 3]) >> 16) <= limit)
        {
            const float x = c.magnitude[i];
            a[i] += (x - a[i]) * ga;
            b[i] += (x - b[i]) * gb;
        }
#endif
}

CIRRUS_NOINLINE void Spectral::recall(const Side& c, float* out, int from, int to) const
{
    const Place2 t = textureAt(now_.position);
    const float* const a = c.texture + t.first * kHalf;
    const float* const b = c.texture + t.second * kHalf;
    const F4 m = splat(t.mix);
    for (int i = from; i < to; i += 4)
    {
        const F4 x = load(a + i);
        store(out + i, x + (load(b + i) - x) * m);
    }
}

CIRRUS_NOINLINE void Spectral::warp(const float* in, float* out, int from, int to) const
{
    const F4 k0 = splat(curve_[0]), k1 = splat(curve_[1]), k2 = splat(curve_[2]), k3 = splat(curve_[3]);
    const F4 low = splat(0.0f), high = splat(static_cast<float>(kBins - 2)), four = splat(4.0f), step = splat(1.0f / kBins);
    F4 i4 = ramp4(static_cast<float>(from), 1.0f);
    for (int i = from; i < to; i += 4)
    {
        const F4 f = i4 * step;
        store(out + i, between(in, vmax(vmin(k3 + f * (k2 + f * (k1 + f * k0)), high), low)));
        i4 = i4 + four;
    }
    if (from == 0)
        out[0] = 0.0f;
    if (to == kBins)
        std::memset(out + kBins, 0, sizeof(float) * (kHalf - kBins));
}

CIRRUS_NOINLINE void Spectral::shift(const float* in, float* out, int from, int to) const
{
    if (ratio_ > 1.0f)
    {
        const F4 step = splat(1.0f / ratio_), four = splat(4.0f);
        F4 i4 = ramp4(static_cast<float>(from), 1.0f);
        for (int i = from; i < to; i += 4)
        {
            store(out + i, between(in, i4 * step));
            i4 = i4 + four;
        }
        if (from == 0)
            out[0] = 0.0f;
        if (to == kBins)
            std::memset(out + kBins, 0, sizeof(float) * (kHalf - kBins));
        return;
    }
    // Down: several partials come together in one. They arrive in order, so two running sums are enough.
    if (from == 0)
        std::memset(out, 0, sizeof(float) * kHalf);
    from = std::max(from, 1);
    int place = static_cast<int>(static_cast<float>(from) * ratio_);
    float here = out[place], next = out[place + 1];
    for (int i = from; i < to; ++i)
    {
        const float at = static_cast<float>(i) * ratio_;
        const int whole = static_cast<int>(at);
        if (whole != place)
        {
            out[place++] = here;
            here = next;
            next = 0.0f;
        }
        const float x = in[i], above = (at - static_cast<float>(whole)) * x;
        here += x - above;
        next += above;
    }
    out[place] = here;
    out[place + 1] = next;
}

CIRRUS_NOINLINE void Spectral::glitch(float* x, int part, int from, int to)
{
    if (glitchKind_ == 0) // hold some partials over their neighbours
    {
        float held = part == 0 ? 0.0f : carried_;
        uint32_t chance = 0;
        for (int i = from; i < to; ++i, chance >>= 4)
        {
            if ((i & 3) == 0)
                chance = random_.word() >> 16;
            if ((chance & 15) == 0)
                held = x[i];
            x[i] = held;
            held = std::min(held * 1.01f, 1e4f);
        }
        carried_ = held;
    }
    else if (glitchKind_ == 1) // up, folding over at the top
    {
        if (part == 0)
        {
            factor_ = 1.0f + static_cast<float>(random_.word() >> 29) * 0.25f;
            carried_ = 0.0f;
        }
        float at = carried_;
        for (int i = from; i < to; ++i)
        {
            at += factor_;
            if (at >= static_cast<float>(kBins))
                at = 0.0f;
            x[i] = x[static_cast<int>(at)];
        }
        carried_ = at;
    }
    else if (glitchKind_ == 2) // the strongest partial goes, the next one takes over
    {
        F4 most = splat(0.0f);
        for (int i = 0; i < kBins; i += 4)
            most = vmax(most, load(x + i));
        float* const strongest = std::find(x, x + kBins, peakOf(most));
        if (strongest != x + kBins)
            *strongest = part == 0 ? 0.0f : *strongest * 8.0f;
    }
    else // some partials leap up, the higher the more
    {
        uint32_t chance = 0;
        for (int i = from; i < to; ++i, chance >>= 4)
        {
            if ((i & 3) == 0)
                chance = random_.word() >> 16;
            if ((chance & 15) == 0)
                x[i] *= static_cast<float>(i) * (1.0f / 16.0f);
        }
    }
}

// SHAPE. Below the middle the levels are rounded down to coarser and coarser steps, so the faint partials go. The steps are
// a share of the loudest partial: the control does the same to a quiet sound as to a loud one, and never silences it.
CIRRUS_NOINLINE void Spectral::quantize(Side& c, float* x, int from, int to)
{
    constexpr float kFull = kSize / 4;     // the level of a full sine
    constexpr float kFade = 0.955f;        // half a second, by frames
    constexpr float kFirstStep = 0.1212f;  // the loudest takes 8 1/4 steps, well away from the next
    const float texture = now_.texture;
    const bool coarse = texture <= 0.48f, bent = texture >= 0.52f;
    if (from == 0)
    {
        F4 most = splat(0.0f);
        if (coarse || bent)
            for (int i = 0; i < kBins; i += 4)
                most = vmax(most, load(x + i));
        norm_ = peakOf(most);
        // A glitch throws some partials far up. Steps as coarse as that would swallow the sound for a second afterwards.
        if (! now_.glitch)
            c.loudest = coarse ? std::max(norm_, c.loudest * kFade) : 0.0f;
    }
    if (coarse)
    {
        const float a = texture * 2.0f;
        const float up = std::max(c.loudest, 0.001f * kFull) * kFirstStep * semitonesToRatio(-108.0f * a * a);
        const float down = 1.0f / up;
        for (int i = from; i < to; i += 4)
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
    else if (bent)
    {
        const F4 inverse = splat(1.0f / (norm_ + 1e-9f)), n = splat(norm_), m = splat((texture - 0.52f) * 2.0f);
        const F4 one = splat(1.0f), four = splat(4.0f);
        for (int i = from; i < to; i += 4)
        {
            const F4 v = load(x + i) * inverse, u = one - v;
            const F4 curved = four * v * u * u * u;
            store(x + i, (v + (curved - v) * m) * n);
        }
    }
    std::memcpy(c.shown + from, x + from, sizeof(float) * static_cast<size_t>(to - from));
}

// A partial that was moved has to turn as fast as it sounds now. The level of partial i came from `place`, and what lay
// around that place is `stretch` times as far apart. So a tone at place + d sounds at i + d * stretch, and all partials
// that belong to it turn alike.
CIRRUS_NOINLINE void Spectral::turnMoved(Side& c, int from, int to)
{
    const F4 k0 = splat(curve_[0]), k1 = splat(curve_[1]), k2 = splat(curve_[2]), k3 = splat(curve_[3]);
    const F4 low = splat(0.0f), high = splat(static_cast<float>(kBins - 2)), step = splat(1.0f / kBins);
    const F4 back = splat(1.0f / ratio_), ratio = splat(ratio_), quarter = splat(16384.0f), half = splat(0.5f);
    F4 i4 = ramp4(static_cast<float>(from), 1.0f);
    for (int i = from; i < to; i += 4)
    {
        F4 place = vmin(i4 * back, high), stretch = ratio;
        if (warps_)
        {
            const F4 f = place * step, slope = (k2 + f * ((k1 + k1) + f * (k0 + k0 + k0))) * step;
            place = vmax(vmin(k3 + f * (k2 + f * (k1 + f * k0)), high), low);
            stretch = ratio * ratioOf(slope, vmax(slope * slope, splat(1.0f / 64.0f))); // at most eight times as wide
        }
        i4 = i4 + splat(4.0f);
#if CIRRUS_NEON
        const int32x4_t s = vcvtq_s32_f32(vaddq_f32(place.v, half.v));
        alignas(16) int32_t at[4];
        vst1q_s32(at, s);
        uint16x4_t turned = vld1_dup_u16(c.turn + at[0]);
        turned = vld1_lane_u16(c.turn + at[1], turned, 1);
        turned = vld1_lane_u16(c.turn + at[2], turned, 2);
        turned = vld1_lane_u16(c.turn + at[3], turned, 3);
        // By how much more or less than its own middle a partial turned.
        const int16x4_t off = vreinterpret_s16_u16(vsub_u16(turned, vshl_n_u16(vreinterpret_u16_s16(vmovn_s32(s)), 14)));
        const float32x4_t d = vaddq_f32(vcvtq_f32_s32(vmovl_s16(off)), vmulq_f32(vsubq_f32(vcvtq_f32_s32(s), place.v), quarter.v));
        static const uint16_t kMiddle[4] = {0, 16384, 32768, 49152}; // i is a multiple of four
        const uint16x4_t more = vadd_u16(vld1_u16(kMiddle), vreinterpret_u16_s16(vmovn_s32(vcvtq_s32_f32(vmulq_f32(d, stretch.v)))));
        vst1_u16(c.own + i, vadd_u16(vld1_u16(c.own + i), more));
#else
        for (int k = 0; k < 4; ++k)
        {
            const int s = static_cast<int>(place.v[k] + half.v[k]);
            const auto off = static_cast<int16_t>(static_cast<uint16_t>(c.turn[s] - (s << 14)));
            const float d = static_cast<float>(off) + (static_cast<float>(s) - place.v[k]) * quarter.v[k];
            const int more = (k << 14) + static_cast<int>(d * stretch.v[k]);
            c.own[i + k] = static_cast<uint16_t>(c.own[i + k] + static_cast<uint32_t>(more));
        }
#endif
    }
}

namespace
{
inline int clampInt(int x, int low, int high) { return std::max(low, std::min(x, high)); }
// The angles x and how far they turn, in groups of four.
CIRRUS_INLINE void addTurns(uint16_t* x, const uint16_t* turn, int n)
{
    for (int i = 0; i < n; i += 4)
    {
#if CIRRUS_NEON
        vst1_u16(x + i, vadd_u16(vld1_u16(x + i), vld1_u16(turn + i)));
#else
        for (int k = i; k < i + 4; ++k)
            x[k] = static_cast<uint16_t>(x[k] + turn[k]);
#endif
    }
}
} // namespace

void Spectral::turnOn(Side& c, int from, int to)
{
    if (warps_ || shifts_)
        turnMoved(c, from, to);
    else
        addTurns(c.own + from, c.turn + from, to - from);
}

// A tone fills a few partials next to each other, and it only keeps its level while these have opposite phases, as the
// window makes them. Those that were moved, or go on turning by themselves, begin anyhow and drift apart. So each follows
// the louder one next to it, and the loudest, which knows best how fast the tone turns, leads them all within a few frames.
CIRRUS_NOINLINE void Spectral::lead(Side& c, int from, int to)
{
#if CIRRUS_NEON
    uint32x4_t last = from == 0 ? vdupq_n_u32(0) : vld1q_u32(reinterpret_cast<const uint32_t*>(level_ + from - 4));
    uint16x4_t lastOwn = from == 0 ? vdup_n_u16(0) : vld1_u16(c.own + from - 4);
    const uint16x4_t opposite = vdup_n_u16(0x8000);
    for (int i = from; i < to; i += 4)
    {
        // Levels are never below zero, so their bits compare like the numbers do.
        const uint32x4_t here = vld1q_u32(reinterpret_cast<const uint32_t*>(level_ + i));
        const uint32x4_t below = vextq_u32(last, here, 3), above = vld1q_u32(reinterpret_cast<const uint32_t*>(level_ + i + 1));
        const uint16x4_t down = vmovn_u32(vcgeq_u32(below, vmaxq_u32(here, above))), up = vmovn_u32(vcgtq_u32(above, here));
        const uint16x4_t own = vld1_u16(c.own + i);
        const uint16x4_t next = vbsl_u16(down, vext_u16(lastOwn, own, 3), vbsl_u16(up, vld1_u16(c.own + i + 1), own));
        vst1_u16(c.own + i, veor_u16(next, vand_u16(vorr_u16(down, up), opposite)));
        last = here;
        lastOwn = own;
    }
#else
    float below = from == 0 ? 0.0f : level_[from - 1];
    uint16_t lastOwn = from == 0 ? uint16_t{0} : c.own[from - 1];
    for (int i = from; i < to; ++i)
    {
        const float here = level_[i], above = level_[i + 1];
        const uint16_t own = c.own[i];
        if (below >= std::max(here, above))
            c.own[i] = lastOwn ^ 0x8000;
        else if (above > here)
            c.own[i] = c.own[i + 1] ^ 0x8000;
        below = here;
        lastOwn = own;
    }
#endif
}

CIRRUS_NOINLINE void Spectral::setPhases(Side& c, int from, int to)
{
    // What turnOn() did not do goes on turning as it did, or is as it came in.
    const int rest = parts_[kTurn] > 0 ? clampInt(kTuned, from, to) : from;
    if (now_.frozen)
        addTurns(c.own + rest, c.turn + rest, to - rest);
    else
        std::memcpy(c.own + rest, c.phase + rest, sizeof(uint16_t) * static_cast<size_t>(to - rest));

    const int32_t amount = scatter_;
    uint32_t* const angle = reinterpret_cast<uint32_t*>(angle_);
#if CIRRUS_NEON
    if (amount <= 0)
    {
        for (int i = from; i < to; i += 4)
            vst1q_u32(angle + i, vmovl_u16(vld1_u16(c.own + i)));
        return;
    }
    uint32x4_t dice = vld1q_u32(dice_);
    const int32x4_t much = vdupq_n_s32(amount), middle = vdupq_n_s32(32768);
    const uint32x4_t turn = vdupq_n_u32(0xffff);
    for (int i = from; i < to; i += 4)
    {
        dice = nextDice(dice);
        const int32x4_t away = vshrq_n_s32(vmulq_s32(vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(dice, 16)), middle), much), 14);
        vst1q_u32(angle + i, vandq_u32(vaddq_u32(vmovl_u16(vld1_u16(c.own + i)), vreinterpretq_u32_s32(away)), turn));
    }
    vst1q_u32(dice_, dice);
#else
    for (int i = from; i < to; ++i)
    {
        uint32_t a = c.own[i];
        if (amount > 0)
            a += static_cast<uint32_t>(((static_cast<int32_t>(nextDie(dice_[i & 3]) >> 16) - 32768) * amount) >> 14);
        angle[i] = a & 0xffff;
    }
#endif
}

// Levels and phases to complex numbers.
CIRRUS_NOINLINE void Spectral::toComplex(int from, int to)
{
    const uint32_t* const angle = reinterpret_cast<const uint32_t*>(angle_);
    for (int i = from; i < to; i += 4)
    {
        const F4 m = load(level_ + i);
        store(br_ + i, m * sines(angle + i, 16384));
        store(bi_ + i, m * sines(angle + i, 0));
    }
    if (from == 0)
        br_[0] = bi_[0] = 0.0f;
    if (to == kBins)
        for (int i = kBins; i < kM; ++i)
            br_[i] = bi_[i] = 0.0f;
}

// Those to the packed transform of a real signal.
CIRRUS_NOINLINE void Spectral::toPacked(int from, int to)
{
    if (from == 0)
        ar_[0] = ai_[0] = 0.0f;
    const F4 half = splat(0.5f);
    for (int k = from + 1; k < to; k += 4)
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

CIRRUS_NOINLINE void Spectral::overlap(const Side& c, int from, int to)
{
    const F4 level = splat(1.0f / static_cast<float>(2 * kM)); // undoes the transform's gain and the four windows' sum
    int at = (frameAt_ + from) % kRing;
    for (int i = from; i < to; i += 8)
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
        float* const y = c.synthesis + at;
        if (i < kSize - kHop && frames_ > 1)
        {
            a = a + load(y);
            b = b + load(y + 4);
        }
        store(y, a);
        store(y + 4, b);
        at += 8;
        if (at >= kRing)
            at = 0;
    }
}

} // namespace cirrus
