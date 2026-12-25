// SPDX-License-Identifier: MIT
//
// The built-in waves: 12 banks of 16, 256 points each, stored as running sums. Reading a sum and taking the difference
// between neighbouring output samples keeps high notes free of aliasing.
#pragma once

#include "common.h"

namespace cirrus
{

constexpr int kBanks = 12, kWavesPerBank = 16, kWavePoints = 256, kWaveStride = kWavePoints + 4;
constexpr float kWaveRoot = 130.81f; // Hz, the pitch at 0 semitones
extern const int16_t kWaves[kBanks * kWavesPerBank * kWaveStride];

// One place between two neighbouring waves of a bank, read at a steady or gliding speed.
struct WaveReader
{
    const int16_t* table = kWaves;
    float mix = 0.0f;
    float phase = 0.0f, frequency = 0.0f; // cycles, cycles per frame
    float previous = 0.0f, lp = 0.0f, lp2 = 0.0f;

    void place(int bank, float wave); // wave 0 .. 1 across the bank
    float read(float at) const;       // at 0 .. 1
    void start(float startPhase, float cyclesPerFrame);
    // Writes n frames (rounded up to 4) of the wave, moving the frequency to `target` on the way.
    void render(float* out, int n, float target);
};

// Rounds to 2^shift steps towards zero, as the modules' coarse characters do.
void crushWave(float* x, int n, int shift);

} // namespace cirrus
