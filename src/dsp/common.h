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
constexpr int kLatency = kBlock - 1; // reads are moved this far towards the record head to make up for the block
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
    static constexpr uint32_t kFactor = 1664525u, kOffset = 1013904223u;
    uint32_t state = 0x21;
    uint32_t word()
    {
        state = state * kFactor + kOffset;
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
    template <bool highPass> void process(float* x, int n)
    {
        float a = s1, b = s2;
        const float rg = r + g;
        for (int i = 0; i < n; ++i)
        {
            const float hp = (x[i] - rg * a - b) * h;
            const float bp = g * hp + a;
            a = g * hp + bp;
            const float lp = g * bp + b;
            b = g * bp + lp;
            x[i] = highPass ? hp : lp;
        }
        s1 = a + 1e-18f;
        s2 = b + 1e-18f;
        s1 -= 1e-18f;
        s2 -= 1e-18f;
    }
};

// Follows the peak at once and lets go slowly, so it only ever turns down what is too loud.
struct Limiter
{
    float peak = 0.5f, smooth = 0.5f, decay = 0.0f, ceiling = 0.9f;
    void init(float decayPerFrame, float maxPeak)
    {
        peak = smooth = 0.5f;
        decay = decayPerFrame;
        ceiling = maxPeak;
    }
    void process(float* l, float* r, int n)
    {
        float p = peak, s = smooth;
        for (int i = 0; i < n; ++i)
        {
            float x = std::max(std::fabs(l[i]), std::fabs(r[i]));
            x = std::min(x, 40.0f);
            const float e = x - p;
            p += (e > 0.0f ? 0.1f : decay) * e;
            const float d = p - s;
            s += (d > 0.0f ? 0.5f : decay) * d;
            if (s > ceiling)
            {
                const float gain = ceiling / s;
                l[i] *= gain;
                r[i] *= gain;
            }
        }
        peak = p;
        smooth = s;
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
