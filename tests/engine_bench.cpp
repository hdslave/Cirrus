// SPDX-License-Identifier: MIT
//
// What the engine costs: one scene per run, 64 frames at a time, for tools/cost.sh to count instructions between
// bench_begin and bench_end. Prints a hash of the sound, to show whether a change altered it.
//   engine_bench SCENE    or, without one, the names of all scenes
#include "dsp/engine.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
__attribute__((used, noinline)) void bench_begin() { __asm__ volatile("" ::: "memory"); }
__attribute__((used, noinline)) void bench_end() { __asm__ volatile("" ::: "memory"); }
}

using namespace cirrus;

namespace
{
struct Scene
{
    const char* name;
    void (*set)(Controls&);
};
void everything(Controls& c)
{
    c.mix = 0.7f;
    c.reverb = 0.6f;
    c.feedback = 0.5f;
    c.modShape = kModSmooth;
    c.modRate = 3.0f;
    c.toTime = true;
    c.toDensity = 0.1f;
}
const Scene kScenes[] = {
    {"default", [](Controls&) {}},
    {"grain-dense", [](Controls& c) { everything(c); c.density = 0.93f; c.size = 0.85f; c.timeRnd = 0.8f; c.pitchRnd = 0.6f; }},
    {"grain-high", [](Controls& c) { everything(c); c.density = 0.95f; c.size = 0.95f; c.pitch = 24.0f; c.timeRnd = 1.0f; c.length = kSeconds16; }},
    {"grain-single", [](Controls& c) { everything(c); c.density = 0.99f; c.size = 0.8f; c.single = true; }},
    {"grain-worn", [](Controls& c) { everything(c); c.density = 0.9f; c.size = 0.8f; c.character = kWornTape; }},
    {"grain-waves", [](Controls& c) { everything(c); c.density = 0.93f; c.size = 0.85f; c.source = kWavesOnly; c.timeRnd = 0.5f; }},
    {"delay", [](Controls& c) { everything(c); c.mode = kDelay; c.density = 0.6f; c.time = 0.6f; c.pitch = 7.0f; c.shape = 0.5f; }},
    {"delay-frozen", [](Controls& c) { everything(c); c.mode = kDelay; c.density = 0.8f; c.pitch = 7.0f; c.shape = 0.6f; c.freeze = true; }},
    {"swarm", [](Controls& c) { everything(c); c.mode = kSwarm; c.density = 0.95f; c.size = 1.0f; c.shape = 0.9f; c.pitch = 12.0f; }},
    {"stretch", [](Controls& c) { everything(c); c.mode = kStretch; c.size = 0.6f; c.pitch = 5.0f; c.density = 0.8f; c.shape = 0.4f; }},
    {"stretch-short", [](Controls& c) { everything(c); c.mode = kStretch; c.size = 0.1f; c.pitch = 5.0f; c.density = 0.8f; c.shape = 0.4f; }},
    {"loop", [](Controls& c) { everything(c); c.mode = kLoop; c.pitch = 7.0f; c.density = 0.8f; c.shape = 0.4f; c.time = 0.3f; }},
    {"spectral", [](Controls& c) { everything(c); c.mode = kSpectral; c.density = 0.9f; c.pitch = 5.0f; c.shape = 0.8f; c.size = 0.3f; }},
    {"spectral-frozen", [](Controls& c) { everything(c); c.mode = kSpectral; c.density = 0.9f; c.shape = 0.3f; c.freeze = true; }},
};
} // namespace

int main(int argc, char** argv)
{
    const Scene* scene = nullptr;
    for (const Scene& s : kScenes)
        if (argc < 2)
            std::puts(s.name);
        else if (! std::strcmp(argv[1], s.name))
            scene = &s;
    if (argc < 2)
        return 0;
    if (! scene)
        return 2;
#if defined(__arm__)
    // As hosts run audio threads: denormal numbers count as zero.
    uint32_t mode;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(mode | (1u << 24)));
#endif
    std::unique_ptr<Engine> engine(new Engine);
    scene->set(engine->controls);
    const bool freeze = engine->controls.freeze;
    engine->controls.freeze = false;
    if (! engine->init(44100.0))
        return 1;
    Random random;
    double phase[3] = {};
    static const double kStep[3] = {220.0 / 44100.0, 331.0 / 44100.0, 1207.0 / 44100.0};
    uint32_t hash = 2166136261u;
    constexpr int kWarm = 1400, kMeasured = 1000;
    for (int b = 0; b < kWarm + kMeasured; ++b)
    {
        float l[64], r[64], x[64], y[64];
        for (int k = 0; k < 64; ++k)
        {
            float v[3];
            for (int i = 0; i < 3; ++i)
            {
                phase[i] += kStep[i];
                phase[i] -= phase[i] >= 1.0 ? 1.0 : 0.0;
                v[i] = static_cast<float>(4.0 * std::fabs(phase[i] - 0.5) - 1.0);
            }
            l[k] = 0.2f * (v[0] + v[1]) + 0.05f * random.centred();
            r[k] = 0.2f * (v[0] + v[2]) + 0.05f * random.centred();
        }
        if (b == kWarm - 100)
            engine->controls.freeze = freeze;
        engine->song({b * 64.0 * 2.0 / 44100.0, 2.0 / 44100.0, true});
        if (b >= kWarm)
            bench_begin();
        engine->process(l, r, x, y, 64);
        if (b >= kWarm)
            bench_end();
        uint32_t words[128];
        std::memcpy(words, x, sizeof x);
        std::memcpy(words + 64, y, sizeof y);
        for (uint32_t w : words)
            hash = (hash ^ w) * 16777619u;
    }
    std::printf("%s %08x\n", scene->name, hash);
    return 0;
}
