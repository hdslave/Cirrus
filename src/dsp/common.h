// SPDX-License-Identifier: MIT
//
// Small pieces shared by the sound engine. The filters, limiter, random numbers and parameter laws follow
// stmlib and the texture modules' firmware (MIT, Copyright Emilie Gillet; see THIRD_PARTY.md).
#pragma once

#include "simd.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace cirrus
{

constexpr int kBlock = 32;           // the wet path always runs in blocks of this many frames
constexpr int kPad = 8;              // spare floats after a block, so the last group of four may run over

inline float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float smoothStep(float t) { return t * t * (3.0f - 2.0f * t); }
inline float crossfade(float a, float b, float t) { return a + (b - a) * t; }
inline int floorInt(float x)
{
    const int i = static_cast<int>(x);
    return x < static_cast<float>(i) ? i - 1 : i;
}

// 2^x, within 1e-7 of the true ratio and exact at whole octaves. No library call: those are costly on the unit.
inline float exp2Fast(float x)
{
    x = clampf(x, -120.0f, 120.0f);
    const int i = floorInt(x);
    const float f = x - static_cast<float>(i);
    const float p =
        1.0f + f * (0.693151739f + f * (0.240159271f + f * (0.0558186762f + f * (0.00899099506f + f * 0.00187931861f))));
    const uint32_t bits = static_cast<uint32_t>(i + 127) << 23;
    float scale;
    std::memcpy(&scale, &bits, sizeof scale);
    return p * scale;
}
inline float semitonesToRatio(float semitones) { return exp2Fast(semitones * (1.0f / 12.0f)); }

inline float softLimit(float x) { return x * (27.0f + x * x) / (27.0f + 9.0f * x * x); }
inline float softClip(float x) { return x < -3.0f ? -1.0f : (x > 3.0f ? 1.0f : softLimit(x)); }

struct Random
{
    uint32_t state = 0x21;
    uint32_t word()
    {
        state = state * 1664525u + 1013904223u;
        return state;
    }
    float unit() { return static_cast<float>(word() >> 8) * (1.0f / 16777216.0f); } // 0 .. 1
    float centred() { return 2.0f * unit() - 1.0f; }
    // Mostly near 0, now and then as far as -1 or 1.
    float peaked()
    {
        const float u = unit();
        return u * (u * (4.0f * u - 6.0f) + 4.0f) - 1.0f;
    }
    // 0.5 with up to +-0.5 of spread around it.
    float around(float spread)
    {
        const float u = unit(), v = unit();
        return 0.5f + (u - 0.5f) * std::min(spread * v, 1.0f);
    }
};

// A value that moves in a straight line over each block.
struct Ramp
{
    float now = 0.0f;
    // The step per frame that takes the value to `target` over one block; the caller adds k * step to `from`.
    struct Line
    {
        float from, step;
        float at(int k) const { return from + step * static_cast<float>(k); }
    };
    Line to(float target)
    {
        const Line l = {now, (target - now) * (1.0f / kBlock)};
        now = target;
        return l;
    }
};

inline float peakOfBlock(const float* l, const float* r)
{
    F4 m = splat(0.0f);
    for (int k = 0; k < kBlock; k += 4)
        m = vmax(m, vmax(vabs(load(l + k)), vabs(load(r + k))));
    return peakOf(m);
}

// From x to y over one block, as far as `from` before it and `to` at its end. The result goes to x.
CIRRUS_INLINE void crossBlocks(float* x, const float* y, float from, float to)
{
    const float slope = (to - from) * (1.0f / kBlock);
    F4 m = ramp4(from + slope, slope);
    const F4 dm = splat(4.0f * slope);
    for (int k = 0; k < kBlock; k += 4)
    {
        const F4 a = load(x + k);
        store(x + k, a + (load(y + k) - a) * m);
        m = m + dm;
    }
}

// The end of a sound that stops or goes on somewhere else: what was heard last, backwards, while it fades. That keeps its
// pitch. A held level would thump under a bright sound, and a cut would click.
class Ending
{
public:
    static constexpr int kFrames = 4 * kBlock; // 3 ms
    void reset() { *this = Ending(); }
    // Every block that is heard.
    void keep(const float* l, const float* r);
    // The sound ends after n frames of this block, which is not kept yet.
    void begin(const float* l, const float* r, int n);
    bool sounds() const { return done_ < kFrames; }
    // Adds the next frames of it. `over`: what is in l and r already comes up meanwhile.
    void process(float* l, float* r, int frames, bool over);

private:
    alignas(16) float past_[2][kFrames] = {}, back_[2][kFrames + kPad] = {};
    float bend_[2] = {}, bendStep_ = 1.0f;
    int block_ = 0, done_ = kFrames;
};

// Numbers so small that they only cost time become 0.
inline float withoutDust(float x) { return x + 1e-18f - 1e-18f; }

// Topology-preserving state variable filter.
struct Svf
{
    float g = 0.01f, r = 1.0f, h = 1.0f, s1 = 0.0f, s2 = 0.0f;
    void reset() { s1 = s2 = 0.0f; }
    // f in cycles per sample, below 0.5
    static float tangent(float f)
    {
        const float f2 = f * f;
        return f * (3.14159265f + f2 * (0.3260f * 31.0062767f + 0.1823f * 306.0196848f * f2));
    }
    void set(float f, float q)
    {
        g = tangent(f);
        r = 1.0f / q;
        h = 1.0f / (1.0f + r * g + g * g);
    }
    void copy(const Svf& o)
    {
        g = o.g;
        r = o.r;
        h = o.h;
    }
    // Both sides at once, with the first one's settings; n is a multiple of 4.
    template <bool highPass> static void process(Svf (&f)[2], float* l, float* r, int n)
    {
        F2 a = both(f[0].s1, f[1].s1), b = both(f[0].s2, f[1].s2);
        const F2 rg = both(f[0].r + f[0].g, f[0].r + f[0].g), g2 = both(f[0].g, f[0].g), h2 = both(f[0].h, f[0].h);
        inPairs(l, r, n, [&](F2 x) __attribute__((always_inline)) {
            const F2 hp = (x - rg * a - b) * h2, up = g2 * hp;
            const F2 bp = up + a, through = g2 * bp;
            a = up + bp;
            const F2 lp = through + b;
            b = through + lp;
            return highPass ? hp : lp;
        });
        apart(a, f[0].s1, f[1].s1);
        apart(b, f[0].s2, f[1].s2);
        for (int c = 0; c < 2; ++c)
        {
            f[c].s1 = withoutDust(f[c].s1);
            f[c].s2 = withoutDust(f[c].s2);
        }
    }
};

// Two low-passes of one pole at once.
inline void lowPasses(float* l, float* r, float& stateL, float& stateR, float coefficient)
{
    F2 s = both(stateL, stateR);
    const F2 k = both(coefficient, coefficient);
    inPairs(l, r, kBlock, [&](F2 x) __attribute__((always_inline)) { return s = s + k * (x - s); });
    apart(s, stateL, stateR);
    stateL = withoutDust(stateL);
    stateR = withoutDust(stateR);
}

// Follows the peak at once and lets go slowly, so it only ever turns down what is too loud.
struct Limiter
{
    float peak = 0.5f, smooth = 0.5f, held = 0.5f, ceiling = 0.9f;
    float decay = 0.0f, holds = 0.0f, lets = 0.0f; // the last two for a whole block
    void init(float sampleRate, float maxPeak)
    {
        decay = 1.0f / (0.25f * sampleRate);
        holds = kBlock / (0.5f * sampleRate);
        lets = kBlock / (4.0f * sampleRate);
        ceiling = maxPeak;
        reset();
    }
    void reset() { peak = smooth = held = 0.5f; }
    // One block.
    void process(float* l, float* r)
    {
        alignas(16) float x[kBlock];
        float most[kBlock / 4], top = 0.0f;
        // After a short peak the sound is back at once. What stays loud is held down evenly: a level that came up again
        // between the waves of a low tone would distort it.
        const F4 floor = splat(held);
        for (int k = 0; k < kBlock; k += 4)
        {
            const F4 v = vmin(vmax(vmax(vabs(load(l + k)), vabs(load(r + k))), floor), splat(40.0f));
            store(x + k, v);
            most[k / 4] = peakOf(v);
        }
        for (const float m : most)
            top = std::max(top, m);
        held += top > held ? holds * (top - held) : -lets * held;
        // It begins softly, from a little below the ceiling: a corner there would tick when a sound first gets that loud.
        constexpr float kKnee = 0.1f;
        constexpr float kRise = 0.1f, kRise4 = 0.3439f, kSmooth = 0.5f, kSmooth4 = 0.9375f; // over one frame, over four
        float p = peak, s = smooth;
        if (std::max(top, std::max(p, s)) <= ceiling - kKnee)
        {
            // Nothing in this block can be turned down, so following it four frames at a time is enough.
            for (const float m : most)
            {
                p += (m > p ? kRise4 : 4.0f * decay) * (m - p);
                s += (p > s ? kSmooth4 : 4.0f * decay) * (p - s);
            }
            peak = p;
            smooth = s;
            return;
        }
        alignas(16) float level[kBlock];
        F2 p2 = both(p), s2 = both(s);
        const F2 down = both(decay), up = both(kRise - decay), upSmooth = both(kSmooth - decay), none = both(0.0f);
        for (int k = 0; k < kBlock; ++k)
        {
            // Up fast, down slowly, without asking which.
            const F2 e = both(x[k]) - p2;
            p2 = p2 + down * e + up * vmax(e, none);
            const F2 d = p2 - s2;
            s2 = s2 + down * d + upSmooth * vmax(d, none);
            store(level + k, s2);
        }
        float unused;
        apart(p2, peak, unused);
        smooth = level[kBlock - 1];
        const F4 c = splat(ceiling), zero = splat(0.0f), wide = splat(2.0f * kKnee), bend = splat(1.0f / (4.0f * kKnee));
        const F4 from = splat(ceiling - kKnee);
        for (int k = 0; k < kBlock; k += 4)
        {
            const F4 above = vmax(load(level + k) - from, zero), knee = vmin(above, wide);
            const F4 gain = ratioOf(c, c + knee * knee * bend + (above - knee));
            store(l + k, load(l + k) * gain);
            store(r + k, load(r + k) * gain);
        }
    }
};

// Slow random movement between random points, for values that have no grain to be picked for.
struct RandomWalk
{
    float phase = 0.0f, frequency = 0.0f, from = 0.0f, to = 1.0f;
    void init(float cyclesPerFrame)
    {
        frequency = cyclesPerFrame;
        phase = 0.0f;
        from = 0.0f;
        to = 1.0f;
    }
    float value(Random& random, float amount, int frames)
    {
        phase += (amount <= 0.0f ? 0.25f : 4.0f) * frequency * static_cast<float>(frames);
        if (phase >= 1.0f)
        {
            phase -= 1.0f;
            from = to;
            to = random.centred();
        }
        return from + (to - from) * smoothStep(phase);
    }
};

// A main control with its RND control. RND picks how a new grain strays from the main value: to the right evenly over
// the range, to the left mostly close by. With the modulator routed to it, RND is instead how much of the modulator
// arrives (right), or how much randomness the modulator lets in (left).
struct Spread
{
    float base = 0.0f, amount = 0.0f, cv = 0.0f;
    bool routed = false;

    float randomness() const { return routed ? std::max(-amount, 0.0f) : std::fabs(amount); }

    float pick(Random& random, float range, bool limit) const
    {
        float v = base;
        if (! routed)
        {
            const float blend = amount > 0.0f ? amount : std::min(1.0f, amount * random.unit() * -3.0f);
            v += (limit ? random.unit() * range - v : random.centred() * range) * blend;
        }
        else if (amount < 0.0f)
            v += std::max(cv, 0.0f) * -amount * random.peaked();
        else
            v += amount * cv;
        return limit ? clamp01(v) : v;
    }
    float walk(Random& random, RandomWalk& w, int frames, float range, bool limit) const
    {
        float v = base;
        if (! routed)
            v += amount * range * w.value(random, amount, frames);
        else if (amount < 0.0f)
            v += std::max(cv, 0.0f) * -amount * w.value(random, 1.0f, frames);
        else
            v += amount * cv;
        return limit ? clamp01(v) : v;
    }
};

// The law of the modules' RND knobs: nothing around the centre, then a gentle curve to full.
inline float attenuverter(float v)
{
    const float a = std::fabs(v) * 0.5f - 0.03f;
    return a <= 0.0f ? 0.0f : clampf(v * a * (1.0f / 0.47f), -1.0f, 1.0f);
}

// Chooses one of n steps, holding on to it a little past its edges.
struct Quantizer
{
    int steps = 1, value = 0;
    float hold = 0.05f;
    void init(int n, float hysteresis)
    {
        steps = n;
        hold = hysteresis;
        value = 0;
    }
    int process(float x) // 0 .. 1
    {
        const float v = x * static_cast<float>(steps) - 0.5f;
        const float side = v > static_cast<float>(value) ? -hold : hold;
        value = std::min(steps - 1, std::max(0, static_cast<int>(v + side + 0.5f)));
        return value;
    }
};

} // namespace cirrus
