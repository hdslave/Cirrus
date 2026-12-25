// SPDX-License-Identifier: MIT
//
// When grains start: a regular or random train, a divided or thinned-out clock, or seeds given by hand.
#pragma once

#include "common.h"

namespace cirrus
{

enum TriggerSource
{
    kFree,  // runs by itself
    kClock, // from the clock
    kHand,  // only while a seed is held
    kTriggerSources
};

// One byte per frame: is a seed held, and does it start here? Clock ticks are held for one frame.
enum : uint8_t
{
    kSeedHeld = 1,
    kSeedStart = 2,
    kSeedNow = 4 // with the clock: one by hand, between the ticks
};

struct Trigger
{
    int frame;        // within the block
    float fraction;   // how much of a frame earlier it really was
    float regularity; // 1 regular .. 0 random
};
struct Triggers
{
    static constexpr int kMost = 8;
    int count = 0;
    Trigger at[kMost];
    void add(int frame, float fraction, float regularity)
    {
        if (count < kMost)
            at[count++] = {frame, fraction, regularity};
    }
};

class TriggerGenerator
{
public:
    void init(float sampleRate);
    // density 0 .. 1; fm in octaves / 5 for the trains. `seeds` has one byte per frame.
    void render(TriggerSource source, const uint8_t* seeds, float density, float linearFm, float expoFm, Random& random,
                Triggers& out);

private:
    void train(const uint8_t* seeds, float frequency, bool randomize, Random& random, Triggers& out);
    void clocked(const uint8_t* seeds, float density, Random& random, Triggers& out);
    void taps(const uint8_t* seeds, float density, Triggers& out);

    float phase_ = 0.0f, ratio_ = 1.0f, maxFrequency_ = 0.0f;
    int sinceTick_ = 0, resetAfter_ = 0, defaultReset_ = 0, ticks_ = 0;
    Quantizer divider_;
};

} // namespace cirrus
