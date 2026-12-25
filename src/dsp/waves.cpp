// SPDX-License-Identifier: MIT
#include "waves.h"

namespace cirrus
{

void WaveReader::place(int bank, float wave)
{
    const float w = clamp01(wave) * static_cast<float>(kWavesPerBank - 1);
    const int i = std::min(static_cast<int>(w), kWavesPerBank - 2);
    mix = w - static_cast<float>(i);
    table = kWaves + (bank * kWavesPerBank + i) * kWaveStride;
}

namespace
{
inline float hermite(const int16_t* t, float f)
{
    const float xm1 = t[0], x0 = t[1], x1 = t[2], x2 = t[3];
    const float c = (x1 - xm1) * 0.5f, v = x0 - x1, w = c + v;
    const float a = w + v + (x2 - x0) * 0.5f, b = w + a;
    return ((a * f - b) * f + c) * f + x0;
}

#if CIRRUS_NEON
CIRRUS_INLINE void gather(const int16_t* const p[4], int offset, float32x4_t x[4])
{
    const int16x4x2_t t01 = vtrn_s16(vld1_s16(p[0] + offset), vld1_s16(p[1] + offset));
    const int16x4x2_t t23 = vtrn_s16(vld1_s16(p[2] + offset), vld1_s16(p[3] + offset));
    const int32x2x2_t even = vtrn_s32(vreinterpret_s32_s16(t01.val[0]), vreinterpret_s32_s16(t23.val[0]));
    const int32x2x2_t odd = vtrn_s32(vreinterpret_s32_s16(t01.val[1]), vreinterpret_s32_s16(t23.val[1]));
    x[0] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_s32(even.val[0])));
    x[1] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_s32(odd.val[0])));
    x[2] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_s32(even.val[1])));
    x[3] = vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_s32(odd.val[1])));
}
#endif
} // namespace

float WaveReader::read(float at) const
{
    const float p = at * static_cast<float>(kWavePoints);
    const int i = std::min(static_cast<int>(p), kWavePoints - 1);
    const float f = p - static_cast<float>(i);
    const float a = hermite(table + i, f), b = hermite(table + i + kWaveStride, f);
    return a + (b - a) * mix;
}

void WaveReader::start(float startPhase, float cyclesPerFrame)
{
    phase = startPhase - static_cast<float>(static_cast<int>(startPhase));
    frequency = cyclesPerFrame;
    previous = read(phase);
    lp = lp2 = 0.0f;
}

CIRRUS_NOINLINE void WaveReader::render(float* out, int n, float target)
{
    const float slope = (target - frequency) / static_cast<float>(n);
    float f = frequency, ph = phase;
    float raw[kBlock + 8];
    raw[0] = previous;
    const F4 half = splat(0.5f), blend = splat(mix);
    for (int k = 0; k < n; k += 4)
    {
        const int16_t* p[4];
        float fraction[4];
        for (int j = 0; j < 4; ++j)
        {
            if (k + j < n)
            {
                f += slope;
                ph += f;
                if (ph >= 1.0f)
                    ph -= 1.0f;
            }
            const float at = ph * static_cast<float>(kWavePoints);
            const int i = std::min(static_cast<int>(at), kWavePoints - 1);
            fraction[j] = at - static_cast<float>(i);
            p[j] = table + i;
        }
        F4 a[4], b[4];
#if CIRRUS_NEON
        float32x4_t g[4];
        gather(p, 0, g);
        for (int i = 0; i < 4; ++i)
            a[i].v = g[i];
        gather(p, kWaveStride, g);
        for (int i = 0; i < 4; ++i)
            b[i].v = g[i];
#else
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
            {
                a[i].v[j] = p[j][i];
                b[i].v[j] = p[j][i + kWaveStride];
            }
#endif
        const F4 x0 = a[0] + (b[0] - a[0]) * blend, x1 = a[1] + (b[1] - a[1]) * blend;
        const F4 x2 = a[2] + (b[2] - a[2]) * blend, x3 = a[3] + (b[3] - a[3]) * blend;
        const F4 fr = load(fraction);
        const F4 c = (x2 - x0) * half, v = x1 - x2, w = c + v;
        const F4 q = w + v + (x3 - x1) * half, r = w + q;
        store(raw + 1 + k, ((q * fr - r) * fr + c) * fr + x1);
    }
    // The frequency moves too little within one block to matter for the level and the smoothing.
    const float scale = 1.0f / (std::max(target, 1e-6f) * 131072.0f);
    const float cutoff = std::min(256.0f * target, 1.0f);
    if (cutoff >= 1.0f)
    {
        const F4 s = splat(scale);
        for (int k = 0; k < n; k += 4)
            store(out + k, (load(raw + 1 + k) - load(raw + k)) * s);
        lp = lp2 = out[n - 1];
    }
    else
    {
        float l = lp, m = lp2;
        for (int k = 0; k < n; ++k)
        {
            l += ((raw[k + 1] - raw[k]) * scale - l) * cutoff;
            m += (l - m) * cutoff;
            out[k] = m;
        }
        for (int k = n; k < ((n + 3) & ~3); ++k)
            out[k] = m; // silent under the envelope, unless what was there before is no number at all
        lp = l;
        lp2 = m;
    }
    previous = raw[n];
    frequency = target;
    phase = ph;
}

void crushWave(float* x, int n, int shift)
{
    const float up = static_cast<float>(1 << shift), down = 1.0f / up;
#if CIRRUS_NEON
    for (int k = 0; k < n; k += 4)
        vst1q_f32(x + k, vmulq_n_f32(vcvtq_f32_s32(vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(x + k), up))), down));
#else
    for (int k = 0; k < n; ++k)
        x[k] = static_cast<float>(static_cast<int>(x[k] * up)) * down;
#endif
}

} // namespace cirrus
