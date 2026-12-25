// SPDX-License-Identifier: MIT
//
// Four floats at a time: NEON where there is one (the unit, Apple silicon), plain loops elsewhere. The compiler does not
// vectorise float loops for the unit by itself, because NEON there flushes denormals, so the inner loops ask for it.
// Every operation is a separate multiply or add in both versions, so both give the same bits for ordinary numbers.
#pragma once

#include <cstdint>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define CIRRUS_NEON 1
#else
#define CIRRUS_NEON 0
#endif

#define CIRRUS_NOINLINE __attribute__((noinline))
#define CIRRUS_INLINE inline __attribute__((always_inline))

namespace cirrus
{

#if CIRRUS_NEON
struct F4
{
    float32x4_t v;
};
CIRRUS_INLINE F4 load(const float* p) { return {vld1q_f32(p)}; }
CIRRUS_INLINE void store(float* p, F4 a) { vst1q_f32(p, a.v); }
CIRRUS_INLINE F4 splat(float x) { return {vdupq_n_f32(x)}; }
CIRRUS_INLINE F4 operator+(F4 a, F4 b) { return {vaddq_f32(a.v, b.v)}; }
CIRRUS_INLINE F4 operator-(F4 a, F4 b) { return {vsubq_f32(a.v, b.v)}; }
CIRRUS_INLINE F4 operator*(F4 a, F4 b) { return {vmulq_f32(a.v, b.v)}; }
CIRRUS_INLINE F4 vmin(F4 a, F4 b) { return {vminq_f32(a.v, b.v)}; }
CIRRUS_INLINE F4 vmax(F4 a, F4 b) { return {vmaxq_f32(a.v, b.v)}; }
CIRRUS_INLINE F4 vabs(F4 a) { return {vabsq_f32(a.v)}; }
CIRRUS_INLINE F4 reverse(F4 a)
{
    const float32x4_t r = vrev64q_f32(a.v);
    return {vcombine_f32(vget_high_f32(r), vget_low_f32(r))};
}
// Four rows of four, written so that out[4 k + j] = row j, column k.
CIRRUS_INLINE void storeInterleaved(float* p, F4 a, F4 b, F4 c, F4 d)
{
    float32x4x4_t t = {{a.v, b.v, c.v, d.v}};
    vst4q_f32(p, t);
}
// Eight floats taken apart into every other one.
CIRRUS_INLINE void split(const float* p, float* even, float* odd)
{
    const float32x4x2_t t = vld2q_f32(p);
    vst1q_f32(even, t.val[0]);
    vst1q_f32(odd, t.val[1]);
}
// Reads between neighbours at four places: x[i] + (x[i + 1] - x[i]) * f for the places i + f, which are not negative.
CIRRUS_INLINE F4 between(const float* x, F4 at)
{
    const int32x4_t whole = vcvtq_s32_f32(at.v);
    int32_t i[4];
    vst1q_s32(i, whole);
    const float32x4_t f = vsubq_f32(at.v, vcvtq_f32_s32(whole));
    const float32x4x2_t t =
        vuzpq_f32(vcombine_f32(vld1_f32(x + i[0]), vld1_f32(x + i[1])), vcombine_f32(vld1_f32(x + i[2]), vld1_f32(x + i[3])));
    return {vaddq_f32(t.val[0], vmulq_f32(vsubq_f32(t.val[1], t.val[0]), f))};
}
CIRRUS_INLINE float peakOf(F4 a)
{
    float32x2_t m = vmax_f32(vget_low_f32(a.v), vget_high_f32(a.v));
    m = vpmax_f32(m, m);
    return vget_lane_f32(m, 0);
}
#else
struct F4
{
    float v[4];
};
CIRRUS_INLINE F4 load(const float* p)
{
    F4 a;
    std::memcpy(a.v, p, sizeof a.v);
    return a;
}
CIRRUS_INLINE void store(float* p, F4 a) { std::memcpy(p, a.v, sizeof a.v); }
CIRRUS_INLINE F4 splat(float x) { return {{x, x, x, x}}; }
#define CIRRUS_LANES(expr)                                                                                             \
    F4 r;                                                                                                              \
    for (int i = 0; i < 4; ++i)                                                                                        \
        r.v[i] = expr;                                                                                                 \
    return r;
CIRRUS_INLINE F4 operator+(F4 a, F4 b) { CIRRUS_LANES(a.v[i] + b.v[i]) }
CIRRUS_INLINE F4 operator-(F4 a, F4 b) { CIRRUS_LANES(a.v[i] - b.v[i]) }
CIRRUS_INLINE F4 operator*(F4 a, F4 b) { CIRRUS_LANES(a.v[i] * b.v[i]) }
CIRRUS_INLINE F4 vmin(F4 a, F4 b) { CIRRUS_LANES(a.v[i] < b.v[i] ? a.v[i] : b.v[i]) }
CIRRUS_INLINE F4 vmax(F4 a, F4 b) { CIRRUS_LANES(a.v[i] > b.v[i] ? a.v[i] : b.v[i]) }
CIRRUS_INLINE F4 vabs(F4 a) { CIRRUS_LANES(a.v[i] < 0 ? -a.v[i] : a.v[i]) }
CIRRUS_INLINE F4 reverse(F4 a) { CIRRUS_LANES(a.v[3 - i]) }
#undef CIRRUS_LANES
CIRRUS_INLINE void storeInterleaved(float* p, F4 a, F4 b, F4 c, F4 d)
{
    for (int k = 0; k < 4; ++k)
    {
        p[4 * k] = a.v[k];
        p[4 * k + 1] = b.v[k];
        p[4 * k + 2] = c.v[k];
        p[4 * k + 3] = d.v[k];
    }
}
CIRRUS_INLINE void split(const float* p, float* even, float* odd)
{
    for (int i = 0; i < 4; ++i)
    {
        even[i] = p[2 * i];
        odd[i] = p[2 * i + 1];
    }
}
CIRRUS_INLINE F4 between(const float* x, F4 at)
{
    F4 r;
    for (int k = 0; k < 4; ++k)
    {
        const int i = static_cast<int>(at.v[k]);
        r.v[k] = x[i] + (x[i + 1] - x[i]) * (at.v[k] - static_cast<float>(i));
    }
    return r;
}
CIRRUS_INLINE float peakOf(F4 a)
{
    float m = a.v[0];
    for (int i = 1; i < 4; ++i)
        m = a.v[i] > m ? a.v[i] : m;
    return m;
}
#endif

// Two sounds at once, one frame after the other: for filters, where each frame needs the one before. `step` takes the two
// sounds' next frames and returns what they become. n is a multiple of 4.
struct F2
{
#if CIRRUS_NEON
    float32x2_t v;
#else
    float v[2];
#endif
};
#if CIRRUS_NEON
CIRRUS_INLINE F2 both(float a, float b)
{
    const float x[2] = {a, b};
    return {vld1_f32(x)};
}
CIRRUS_INLINE void apart(F2 x, float& a, float& b)
{
    a = vget_lane_f32(x.v, 0);
    b = vget_lane_f32(x.v, 1);
}
CIRRUS_INLINE F2 both(float x) { return {vdup_n_f32(x)}; }
CIRRUS_INLINE void store(float* p, F2 a) { vst1_lane_f32(p, a.v, 0); } // the first of them
CIRRUS_INLINE F2 vmax(F2 a, F2 b) { return {vmax_f32(a.v, b.v)}; }
CIRRUS_INLINE F2 operator+(F2 a, F2 b) { return {vadd_f32(a.v, b.v)}; }
CIRRUS_INLINE F2 operator-(F2 a, F2 b) { return {vsub_f32(a.v, b.v)}; }
CIRRUS_INLINE F2 operator*(F2 a, F2 b) { return {vmul_f32(a.v, b.v)}; }
template <class Step> CIRRUS_INLINE void inPairs(float* l, float* r, int n, Step step)
{
    for (int k = 0; k < n; k += 4)
    {
        float32x4x2_t t = vzipq_f32(vld1q_f32(l + k), vld1q_f32(r + k));
        const F2 a = step(F2{vget_low_f32(t.val[0])}), b = step(F2{vget_high_f32(t.val[0])});
        const F2 c = step(F2{vget_low_f32(t.val[1])}), d = step(F2{vget_high_f32(t.val[1])});
        t = vuzpq_f32(vcombine_f32(a.v, b.v), vcombine_f32(c.v, d.v));
        vst1q_f32(l + k, t.val[0]);
        vst1q_f32(r + k, t.val[1]);
    }
}
#else
CIRRUS_INLINE F2 both(float a, float b) { return {{a, b}}; }
CIRRUS_INLINE void apart(F2 x, float& a, float& b)
{
    a = x.v[0];
    b = x.v[1];
}
CIRRUS_INLINE F2 both(float x) { return {{x, x}}; }
CIRRUS_INLINE void store(float* p, F2 a) { *p = a.v[0]; } // the first of them
CIRRUS_INLINE F2 vmax(F2 a, F2 b) { return {{a.v[0] > b.v[0] ? a.v[0] : b.v[0], a.v[1] > b.v[1] ? a.v[1] : b.v[1]}}; }
CIRRUS_INLINE F2 operator+(F2 a, F2 b) { return {{a.v[0] + b.v[0], a.v[1] + b.v[1]}}; }
CIRRUS_INLINE F2 operator-(F2 a, F2 b) { return {{a.v[0] - b.v[0], a.v[1] - b.v[1]}}; }
CIRRUS_INLINE F2 operator*(F2 a, F2 b) { return {{a.v[0] * b.v[0], a.v[1] * b.v[1]}}; }
template <class Step> CIRRUS_INLINE void inPairs(float* l, float* r, int n, Step step)
{
    for (int k = 0; k < n; ++k)
    {
        const F2 x = step(both(l[k], r[k]));
        l[k] = x.v[0];
        r[k] = x.v[1];
    }
}
#endif

// n / d for a positive d, within a few parts in ten million.
CIRRUS_INLINE F4 ratioOf(F4 n, F4 d)
{
#if CIRRUS_NEON
    float32x4_t r = vrecpeq_f32(d.v);
    r = vmulq_f32(r, vrecpsq_f32(d.v, r));
    r = vmulq_f32(r, vrecpsq_f32(d.v, r));
    return {vmulq_f32(n.v, r)};
#else
    F4 r;
    for (int i = 0; i < 4; ++i)
        r.v[i] = n.v[i] / d.v[i];
    return r;
#endif
}

// {start, start + step, start + 2 step, start + 3 step}
CIRRUS_INLINE F4 ramp4(float start, float step)
{
    const float v[4] = {start, start + step, start + 2 * step, start + 3 * step};
    return load(v);
}

} // namespace cirrus
