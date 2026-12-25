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
                                 {4, 2190}, {2, 2430}, {8, 2410}, {8, 3300}, {8, 3600}, {4, 510}, {4, 2600}, {16, 1920},
                                 {8, 3800}, {4, 2320}, {4, 2990}, {4, 2200}, {4, 2000}, {2, 3700}, {2, 2500}, {8, 1960}};

// These say in which block a frame takes its random numbers, which it shares with the rest of the effect. They are the
// weights the work was once spread by. The sound hangs on them, so they stay as they are, whatever the work costs now.
constexpr int kWeights[kEnd] = {8000, 7000, 7000,  7000,  7000,  7000, 5000, 24000, 5000, 4000, 30000, 26000,
                                2000, 8000, 14000, 18000, 0,     7000, 7000, 7000,  7000, 7000, 5000,  9000};

struct Float2
{
    F4 re, im;
};
CIRRUS_INLINE Float2 times(F4 ar, F4 ai, F4 br, F4 bi) { return {ar * br - ai * bi, ar * bi + ai * br}; }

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

// DENSITY: how much of the textures is renewed.
inline float refreshOf(float density) { return 0.01f + 0.99f * density; }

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
    const size_t side = 2 * kRing + static_cast<size_t>(textureFloats()) + 2 * kHalf + kHalf; // the last: two arrays of 16 bits
    return 2 * side + kSize + 2 * (3 * kM / 2 * 2) + 6 * (kM / 4) + kLater + kHalf + 4 * kM + 2 * (kHalf + 8) + 64;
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
    later_ = take(kLater);
    ramp_ = take(kHalf);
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
    // How far up each partial is, for the warp, summed step by step.
    float f = 0.0f;
    for (int i = 0; i < kBins; ++i, f += 1.0f / static_cast<float>(kBins))
        ramp_[i] = f;
    leapFactor_ = 1;
    leapOffset_ = 0;
    for (int i = 0; i < kBins; ++i)
    {
        leapFactor_ *= Random::kFactor;
        leapOffset_ = leapOffset_ * Random::kFactor + Random::kOffset;
    }
    reset();
}

void Spectral::reset()
{
    for (auto& blank : blank_)
        blank.store(true, std::memory_order_release);
    at_ = frameAt_ = blocks_ = wiped_ = 0;
    working_ = false;
    glitchKind_ = 0;
    glitchAsked_ = false;
}

// Wipes a share of the memory. The first frame starts when all is done; what is read before that is wiped just in time.
CIRRUS_NOINLINE void Spectral::wipe()
{
    static_assert(kWipes * kBlock == kHop && (kRing - kHop) % kWipes == 0 && kTextures * kHalf % kWipes == 0, "it comes out even");
    constexpr int kShare = (kRing - kHop) / kWipes, kPerTexture = kTextures * kHalf / kWipes, kOfHalf = kHalf / kWipes;
    const auto zero = [](float* p, int n) {
        const F4 none = splat(0.0f);
        for (int i = 0; i < n; i += 8)
        {
            store(p + i, none);
            store(p + i + 4, none);
        }
    };
    for (Side& c : side_)
    {
        for (float* ring : {c.analysis, c.synthesis})
        {
            zero(ring + at_, kBlock);
            zero(ring + kHop + wiped_ * kShare, kShare);
        }
        if (blank_[&c - side_].load(std::memory_order_relaxed)) // or they came with a recording
        {
            zero(c.texture + wiped_ * kPerTexture, kPerTexture);
            zero(reinterpret_cast<float*>(c.turn) + wiped_ * kOfHalf / 2, kOfHalf / 2);
        }
        zero(reinterpret_cast<float*>(c.phase) + wiped_ * kOfHalf / 2, kOfHalf / 2);
        zero(c.shown + wiped_ * kOfHalf, kOfHalf);
    }
    if (++wiped_ == kWipes)
        for (auto& blank : blank_)
            blank.store(false, std::memory_order_release);
}

void Spectral::process(const float* l, const float* r, const Settings& s, Random& random, float* outL, float* outR)
{
    if (wiped_ < kWipes)
        wipe();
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

    if (++blocks_ >= kSlots)
    {
        blocks_ = 0;
        now_ = s;
        now_.glitch = glitchAsked_;
        glitchAsked_ = false;
        plan();
    }
    if (! working_)
        return;
    while (drawn_ < kDraws * sides_ && drawAt_[drawn_] <= blocks_)
        draw(drawn_++, random);
    // An even share of what is left; the last block of the frame finishes it.
    const int slots = kSlots - blocks_;
    const int goal = slots <= 1 ? -1 : left_ - static_cast<int>(static_cast<float>(left_) / static_cast<float>(slots)) - 1;
    while (working_ && left_ > goal && open())
        piece();
}

// The block, counted from the start of the frame, in which a step has its turn by kWeights.
int Spectral::blockOf(int side, int step) const
{
    int all = 0, before = 0, frame = 0;
    for (int i = 0; i < kEnd; ++i)
    {
        const int weight = now_.frozen && i <= kKeep ? 1 : kWeights[i];
        all += kWeights[i];
        frame += weight;
        before += i < step ? weight : 0;
    }
    return (side * frame + before) / (all * sides_ / (kSlots - 1) + 1);
}

// What this frame needs.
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
    scatter_ = scatterOf(now_.density);
    sides_ = now_.stereo ? 2 : 1;

    for (int i = 0; i < kEnd; ++i)
    {
        parts_[i] = kShares[i].parts;
        cost_[i] = kShares[i].cost;
        if ((now_.frozen && i <= kKeep) || (i == kWarp && ! warps_) || (i == kShift && ! shifts_) || (i == kGlitch && ! now_.glitch))
            parts_[i] = 0;
    }
    if (refreshOf(now_.density) < 0.5f)
        cost_[kKeep] = 3060; // by chance
    if (ratio_ < 1.0f)
        cost_[kShift] = 5280;
    if (now_.texture <= 0.48f || now_.texture >= 0.52f)
        cost_[kQuantize] = now_.texture < 0.5f ? 2400 : 3060;
    if (glitchKind_ == 2)
        parts_[kGlitch] = std::min(parts_[kGlitch], 2);
    left_ = 0;
    for (int i = 0; i < kEnd; ++i)
        left_ += parts_[i] * cost_[i] * sides_;
    drawn_ = 0;
    for (int side = 0; side < sides_; ++side)
    {
        drawAt_[side * kDraws + kKeepDraw] = blockOf(side, kKeep);
        drawAt_[side * kDraws + kGlitchDraw] = blockOf(side, kGlitch);
        drawAt_[side * kDraws + kPhaseDraw] = blockOf(side, kPhases);
        recallAt_[side] = blockOf(side, kRecall);
    }
    sideNow_ = step_ = part_ = 0;
    working_ = true;
}

void Spectral::draw(int which, Random& random)
{
    const int side = which / kDraws;
    auto& dice = dice_[side];
    if (which % kDraws == kGlitchDraw)
    {
        dice.glitch = random;
        if (! now_.glitch)
        {
            if (side == 0)
                glitchKind_ = static_cast<int>(random.word() >> 30);
        }
        else if (glitchKind_ == 1)
            random.word();
        else if (glitchKind_ != 2) // one for each partial
            random.state = random.state * leapFactor_ + leapOffset_;
        return;
    }
    const bool keeps = which % kDraws == kKeepDraw;
    if (keeps && (now_.frozen || refreshOf(now_.density) >= 0.5f))
        return;
    for (uint32_t& x : keeps ? dice.keep : dice.phase)
        x = random.word();
}

// Whether the next piece has what it needs. The textures are read no sooner than blockOf() says, because others may come
// with a recording at any time.
bool Spectral::open() const
{
    switch (step_)
    {
    case kKeep: return drawn_ > sideNow_ * kDraws + kKeepDraw;
    case kRecall: return recallAt_[sideNow_] <= blocks_;
    case kGlitch: return drawn_ > sideNow_ * kDraws + kGlitchDraw;
    case kPhases: return drawn_ > sideNow_ * kDraws + kPhaseDraw;
    default: return true;
    }
}

void Spectral::piece()
{
    if (part_ < parts_[step_])
    {
        left_ -= cost_[step_];
        work(side_[sideNow_], step_, part_, parts_[step_]);
        ++part_;
    }
    if (part_ < parts_[step_])
        return;
    part_ = 0;
    if (++step_ < kEnd)
        return;
    step_ = 0;
    working_ = ++sideNow_ < sides_;
}

// Does the work up to the end of that step.
void Spectral::finish(int side, int step)
{
    while (working_ && (sideNow_ < side || (sideNow_ == side && step_ <= step)))
        piece();
}

void Spectral::exchange(int side, float*& texture, uint16_t*& turn)
{
    Side& c = side_[side];
    // The frame in work reads and writes the old ones before its turn has come, and the new ones after that.
    const bool works = working_ && side < sides_;
    if (works)
        for (const int step : {kPolar, kKeep, kRecall, kPhases})
            if (blockOf(side, step) <= blocks_)
                finish(side, step);
    if (works && ! now_.frozen && blockOf(side, kPolar) > blocks_ && (sideNow_ > side || (sideNow_ == side && step_ >= kPolar)))
    {
        finish(side, kPolar);
        std::memcpy(turn + 1, c.turn + 1, sizeof(uint16_t) * (kBins - 1));
    }
    std::swap(c.texture, texture);
    std::swap(c.turn, turn);
    blank_[side].store(false, std::memory_order_release);
}

void Spectral::work(Side& c, int step, int part, int parts)
{
    const int from = part * kSize / parts, to = (part + 1) * kSize / parts; // of the window
    // Of the partials: kHalf of them in groups of four.
    const int low = from / 2 & ~3, high = std::min(to / 2 & ~3, kBins);
    // What is recalled goes where the first step that changes it expects it.
    float* const recalled = warps_ || ! shifts_ ? levelA_ : levelB_;
    auto& dice = dice_[&c - side_];
    switch (step)
    {
    case kLoad: loadWindow(c, from, to); break;
    case kPolar: toPolar(c, low, high); break;
    case kKeep: keep(c, dice.keep, low, high); break;
    case kRecall: recall(c, recalled, part * kHalf / parts, (part + 1) * kHalf / parts); break;
    case kWarp: warp(levelA_, levelB_, low, high); break;
    case kShift: shift(levelB_, levelA_, low, high); break;
    case kGlitch: glitch(level_, dice.glitch, part, low, high); break;
    case kQuantize: quantize(c, level_, low, high); break;
    case kPhases: setPhases(c, dice.phase, low, high); break;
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
CIRRUS_INLINE uint32x4_t nextDice(uint32x4_t v)
{
    return vaddq_u32(vmulq_u32(v, vdupq_n_u32(Random::kFactor)), vdupq_n_u32(Random::kOffset));
}
#else
CIRRUS_INLINE uint32_t nextDie(uint32_t& s)
{
    s = s * Random::kFactor + Random::kOffset;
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

CIRRUS_NOINLINE void Spectral::keep(Side& c, uint32_t* dice, int from, int to)
{
    const Place2 t = textureAt(now_.position);
    float* const a = c.texture + t.first * kHalf;
    float* const b = c.texture + t.second * kHalf;
    float ga = 1.0f - t.mix, gb = t.mix;
    const float refresh = refreshOf(now_.density);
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
    uint32x4_t d = vld1q_u32(dice);
    const uint32x4_t most = vdupq_n_u32(limit);
    const float32x4_t na = vdupq_n_f32(ga), nb = vdupq_n_f32(gb);
    for (int i = from; i < to; i += 4)
    {
        d = nextDice(d);
        const uint32x4_t renew = vcleq_u32(vshrq_n_u32(d, 16), most);
        const float32x4_t x = vld1q_f32(c.magnitude + i), oldA = vld1q_f32(a + i), oldB = vld1q_f32(b + i);
        vst1q_f32(a + i, vbslq_f32(renew, vaddq_f32(oldA, vmulq_f32(vsubq_f32(x, oldA), na)), oldA));
        vst1q_f32(b + i, vbslq_f32(renew, vaddq_f32(oldB, vmulq_f32(vsubq_f32(x, oldB), nb)), oldB));
    }
    vst1q_u32(dice, d);
#else
    for (int i = from; i < to; ++i)
        if ((nextDie(dice[i & 3]) >> 16) <= limit)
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
    const F4 low = splat(0.0f), high = splat(static_cast<float>(kBins - 2));
    for (int i = from; i < to; i += 4)
    {
        const F4 f = load(ramp_ + i);
        store(out + i, between(in, vmax(vmin(k3 + f * (k2 + f * (k1 + f * k0)), high), low)));
    }
    if (from == 0)
        out[0] = 0.0f;
    if (to == kBins)
        std::memset(out + kBins, 0, sizeof(float) * (kHalf - kBins));
}

CIRRUS_NOINLINE void Spectral::shift(const float* in, float* out, int from, int to)
{
    float at = from == 0 ? 1.0f : carried_;
    const int first = std::max(from, 1);
    if (ratio_ > 1.0f)
    {
        const float step = 1.0f / ratio_;
        for (int i = first; i < to; ++i, at += step)
        {
            const int whole = static_cast<int>(at);
            out[i] = in[whole] + (in[whole + 1] - in[whole]) * (at - static_cast<float>(whole));
        }
        carried_ = at;
        if (from == 0)
            out[0] = 0.0f;
        if (to == kBins)
            std::memset(out + kBins, 0, sizeof(float) * (kHalf - kBins));
        return;
    }
    // Down: several partials come together in one. They arrive in order, so two running sums are enough.
    if (from == 0)
        std::memset(out, 0, sizeof(float) * kHalf);
    const float ratio = ratio_;
    int place = static_cast<int>(at);
    float here = out[place], next = out[place + 1];
    for (int i = first; i < to; ++i, at += ratio)
    {
        const int whole = static_cast<int>(at);
        if (whole != place)
        {
            out[place++] = here;
            here = next;
            next = 0.0f;
        }
        const float f = at - static_cast<float>(whole);
        here += (1.0f - f) * in[i];
        next += f * in[i];
    }
    out[place] = here;
    out[place + 1] = next;
    carried_ = at;
}

CIRRUS_NOINLINE void Spectral::glitch(float* x, Random& random, int part, int from, int to)
{
    if (glitchKind_ == 0) // hold some partials over their neighbours
    {
        float held = part == 0 ? 0.0f : carried_;
        Random dice = random;
        for (int i = from; i < to; ++i)
        {
            if ((dice.word() >> 28) == 0)
                held = x[i];
            x[i] = held;
            held = std::min(held * 1.01f, 1e4f);
        }
        random = dice;
        carried_ = held;
    }
    else if (glitchKind_ == 1) // up, folding over at the top
    {
        if (part == 0)
        {
            factor_ = 1.0f + static_cast<float>(random.word() >> 29) * 0.25f;
            carried_ = 0.0f;
        }
        const float factor = factor_;
        float at = carried_;
        for (int i = from; i < to; ++i)
        {
            at += factor;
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
        Random dice = random;
        for (int i = from; i < to; ++i)
            if ((dice.word() >> 28) == 0)
                x[i] *= static_cast<float>(i) * (1.0f / 16.0f);
        random = dice;
    }
}

CIRRUS_NOINLINE void Spectral::quantize(Side& c, float* x, int from, int to)
{
    const float texture = now_.texture;
    if (texture <= 0.48f)
    {
        const float a = texture * 2.0f;
        const float down = 32768.0f * 0.5f * semitonesToRatio(-108.0f * (1.0f - a * a)) / static_cast<float>(kSize);
        const float up = 1.0f / down;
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
    else if (texture >= 0.52f)
    {
        if (from == 0)
        {
            F4 most = splat(0.0f);
            for (int i = 0; i < kBins; i += 4)
                most = vmax(most, load(x + i));
            norm_ = peakOf(most);
        }
        const F4 inverse = splat(1.0f / (norm_ + 1e-9f)), n = splat(norm_), m = splat((texture - 0.52f) * 2.0f);
        const F4 one = splat(1.0f), four = splat(4.0f);
        for (int i = from; i < to; i += 4)
        {
            const F4 v = load(x + i) * inverse, u = one - v;
            const F4 bent = four * v * u * u * u;
            store(x + i, (v + (bent - v) * m) * n);
        }
    }
    std::memcpy(c.shown + from, x + from, sizeof(float) * static_cast<size_t>(to - from));
}

CIRRUS_NOINLINE void Spectral::setPhases(Side& c, uint32_t* dice, int from, int to)
{
    const int32_t amount = scatter_;
    uint32_t* const angle = reinterpret_cast<uint32_t*>(angle_);
#if CIRRUS_NEON
    const float32x4_t ratio = vdupq_n_f32(ratio_);
    const auto turnOn = [&](int i, uint16x4_t phase) {
        const int32x4_t more = vcvtq_s32_f32(vmulq_f32(vcvtq_f32_u32(vmovl_u16(vld1_u16(c.turn + i))), ratio));
        vst1_u16(c.phase + i, vadd_u16(phase, vmovn_u32(vreinterpretq_u32_s32(more))));
    };
    if (amount <= 0)
    {
        for (int i = from; i < to; i += 4)
        {
            const uint16x4_t phase = vld1_u16(c.phase + i);
            vst1q_u32(angle + i, vmovl_u16(phase));
            turnOn(i, phase);
        }
        return;
    }
    uint32x4_t d = vld1q_u32(dice);
    const int32x4_t much = vdupq_n_s32(amount), middle = vdupq_n_s32(32768);
    const uint32x4_t turn = vdupq_n_u32(0xffff);
    for (int i = from; i < to; i += 4)
    {
        d = nextDice(d);
        const int32x4_t away = vshrq_n_s32(vmulq_s32(vsubq_s32(vreinterpretq_s32_u32(vshrq_n_u32(d, 16)), middle), much), 14);
        const uint16x4_t phase = vld1_u16(c.phase + i);
        vst1q_u32(angle + i, vandq_u32(vaddq_u32(vmovl_u16(phase), vreinterpretq_u32_s32(away)), turn));
        turnOn(i, phase);
    }
    vst1q_u32(dice, d);
#else
    for (int i = from; i < to; ++i)
    {
        const int32_t away = amount > 0 ? ((static_cast<int32_t>(nextDie(dice[i & 3]) >> 16) - 32768) * amount) >> 14 : 0;
        angle[i] = (static_cast<uint32_t>(c.phase[i]) + static_cast<uint32_t>(away)) & 0xffff;
        c.phase[i] = static_cast<uint16_t>(
            c.phase[i] + static_cast<uint32_t>(static_cast<int32_t>(static_cast<float>(c.turn[i]) * ratio_)));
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
        if (i < kSize - kHop)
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
