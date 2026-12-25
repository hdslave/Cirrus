// SPDX-License-Identifier: MIT
//
// The second module's delay: up to eight taps that fade into each other when the time changes, a tremolo that follows
// the delay time, pitch shifting, and slices of the recording while it is frozen.
#pragma once

#include "fx.h"
#include "triggers.h"

namespace cirrus
{

class Delay
{
public:
    void init(float sampleRate);
    void reset();

    struct Settings
    {
        TriggerSource source;
        const uint8_t* seeds;
        float density, linearFm, expoFm;
        const Spread* time;
        const Spread* shape;
        float ratio;     // pitch
        float bandwidth; // 0 dark .. 0.5 open .. 1 thin
        bool frozen;
    };
    // Adds one block to l and r. The starts of the loudest echo or slice go into `starts`.
    void render(const Tape& tape, const Settings& s, Random& random, float* l, float* r, Triggers& starts);
    int places(const Tape& tape, bool frozen, float* place, float* level) const; // for the screen

private:
    static constexpr int kTaps = 8, kHeads = 4;
    static constexpr int kMinDelay = 68;
    static constexpr int kWindow = 2048; // for the pitch shift

    struct Clock
    {
        float interval[2] = {}, average = 0.0f, fade = 1.0f, fadeStep = 0.0f, sensitivity = 1.0f;
        float shortestFade = 0.0f, longestFade = 0.0f, quickFade = 0.0f, jitter = 0.0f;
        int since = 0, longest = 0, rotate = 0;
        bool change = false, turned = false;
        float fadeFrom = 1.0f;
        float of(int i) const { return interval[(i + rotate) & 1]; }
        int newest() const { return (rotate + 1) & 1; }
        float gain(int i, float f) const { return ((i + rotate) & 1) ? f : 1.0f - f; }
    };
    struct Head
    {
        int start = 0, remaining = 0, middle = 0;
        float phase = 0.0f, step = 0.0f;
    };
    struct Tap
    {
        double delay = 0.0;
        float gain = 0.0f, phase = 0.0f;
    };

    void clockBlock(const uint8_t* seeds, bool taps, int tape);
    void renderTaps(const Tape& tape, const float ratios[2], const float gains[2], float multiplier, float shape,
                    float* l, float* r, Triggers& starts);
    void renderSlices(const Tape& tape, const float ratios[2], const float gains[2], float slice, float shape,
                      float* l, float* r, Triggers& starts);
    void playAt(const Tape& tape, double delay, double drift, bool frozen, int at, int frames, const float* envelope,
                float* l, float* r);

    float sampleRate_ = 44100.0f;
    Clock clock_;
    Head master_[kHeads], slave_[kHeads];
    float carry_[kHeads] = {};
    float level_[kHeads] = {}, secondLevel_ = 0.0f; // of the slices, as the last block ended
    Quantizer slices_[kHeads];
    Tap taps_[kTaps];
    ShiftWindow shift_;
    float ratio_ = 1.0f;
    float shifted_ = 0.0f, shiftSlope_ = 0.0f; // how much of the sound is shifted: before this block, and its change a frame
    Ending ending_;
    RandomWalk timeWalk_, shapeWalk_;
    float wobble_ = 0.0f;
    float densityHeld_ = 0.0f, fmHeld_ = 0.0f, sliceHeld_ = 0.0f;
    float linearFm_ = 0.0f, multiplier_ = 0.0f, shape_ = 0.0f, lastShape_ = 0.0f;
    bool frozen_ = false, fresh_ = true;
    Svf filter_[2];
    float filterMix_ = 0.0f;
    bool dark_ = false; // the filter takes the treble away, not the bass
};

} // namespace cirrus
