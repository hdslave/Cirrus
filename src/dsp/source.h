// SPDX-License-Identifier: MIT
//
// What feeds the engine besides the track: the wave voice, the input gain that sets itself, and the modulator that
// stands in for the modules' CV inputs.
#pragma once

#include "waves.h"

namespace cirrus
{

// The continuous wave the second module plays when nothing is plugged in.
class WaveVoice
{
public:
    void init(float sampleRate);
    void reset();
    // Writes one block. `gate` lets the voice in and out; at 0 for long enough nothing is computed.
    void render(int bank, int crush, bool frozen, const Spread& wave, float semitones, bool gate, Random& random, float* out);
    bool silent() const { return level_ <= 0.0f; }

private:
    float sampleRate_ = 44100.0f, attack_ = 0.1f, release_ = 0.01f, slew_ = 0.1f;
    float level_ = 0.0f, place_ = 0.0f, fade_ = 1.0f, fadeStep_ = 0.05f;
    int bank_ = 0;
    bool fresh_ = true;
    RandomWalk walk_;
    WaveReader reader_;
};

// Sets the input gain from the peaks of the first five seconds, then follows slowly.
class GainControl
{
public:
    void init(float sampleRate);
    void learn(); // listen again from the start
    void set(float gain) { gain_ = gain; }
    float process(float peak); // once per block, returns the gain
    bool learning() const { return time_ < kLearnUntil; }
    float gain() const { return gain_; }

private:
    static constexpr float kIgnore = 1.0f, kLearnUntil = 6.0f; // seconds
    float block_ = 0.0f, time_ = 100.0f, peak_ = 0.1f, gain_ = 1.0f, learned_ = 1.0f;
};

enum ModShape
{
    kModOff,
    kModSine,
    kModTriangle,
    kModRampUp,
    kModRampDown,
    kModSquare,
    kModStep,    // sample and hold
    kModSmooth,  // random, gliding
    kModFollow,  // the level of the input
    kModShapes
};

class Modulator
{
public:
    void init(float sampleRate);
    void reset();
    // One value per block, -1 .. 1 (the follower 0 .. 1). `cycles` is the length of the block in periods; with `locked`
    // the phase comes from the song instead.
    float next(ModShape shape, float cycles, bool locked, float songPhase, uint32_t songCycle, float inputPeak, Random& random);

private:
    float phase_ = 0.0f, held_ = 0.0f, before_ = 0.0f, after_ = 0.0f, level_ = 0.0f, fall_ = 0.01f;
    uint32_t cycle_ = 0;
};

} // namespace cirrus
