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
CIRRUS_INLINE float peakOf(F4 a)
{
    float32x2_t m = vmax_f32(vget_low_f32(a.v), vget_high_f32(a.v));
    m = vpmax_f32(m, m);
    return vget_lane_f32(m, 0);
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
CIRRUS_INLINE float peakOf(F4 a)
{
    float m = a.v[0];
    for (int i = 1; i < 4; ++i)
        m = a.v[i] > m ? a.v[i] : m;
    return m;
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
