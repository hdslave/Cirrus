// SPDX-License-Identifier: MIT
//
// What the sound goes through after the grains: reverb, diffusion, a pitch shifter, and an unsteady tape machine.
#pragma once

#include "tape.h"

namespace cirrus
{

// A delay line that is written and read one block at a time. Every delay read from it is longer than a block.
struct Line
{
    static constexpr int kGuard = kBlock + 4;
    float* data = nullptr;
    int size = 0, at = 0;
    bool stale = true; // what lies ahead of `at` is from before the last clear()
    static int sizeFor(int longest) { return ((longest + kBlock - 1) & ~(kBlock - 1)) + kBlock; }
    static int floatsFor(int longest) { return sizeFor(longest) + kGuard; }
    void place(float* memory, int longest)
    {
        data = memory;
        size = sizeFor(longest);
        clear();
    }
    // Empty at once. Whoever reads it wipes with freshen() what is stale just before: wiping it all takes the SP-16 too long
    // for one block.
    void clear()
    {
        at = 0;
        stale = true;
    }
    void write(const float* x)
    {
        for (int k = 0; k < kBlock; k += 4)
            store(data + at + k, load(x + k));
        written();
    }
    void written() // the block at `at` is new
    {
        if (at < kGuard)
            std::memcpy(data + size + at, data + at, sizeof(float) * static_cast<size_t>(std::min(kBlock, kGuard - at)));
        at += kBlock;
        if (at >= size)
        {
            at = 0;
            stale = false;
        }
    }
    // The block written `delay` frames before the one that comes next.
    const float* before(int delay) const
    {
        int p = at - delay;
        if (p < 0)
            p += size;
        return data + p;
    }
    // Before the first round is over: n frames from there on were not written yet if they lie ahead.
    void freshen(int delay, int n)
    {
        const int p = at - delay + size;
        if (stale && p < size)
            std::memset(data + p, 0, sizeof(float) * static_cast<size_t>(std::min(n, size - p)));
    }
};

// Slow sines for modulation, 0 .. 1.
struct Lfo
{
    float phase = 0.0f;
    float step(float cycles)
    {
        phase += cycles;
        if (phase >= 1.0f)
            phase -= 1.0f;
        const float x = phase < 0.5f ? 4.0f * phase - 1.0f : 3.0f - 4.0f * phase;
        return 0.5f + 0.25f * x * (3.0f - x * x);
    }
};

class Reverb
{
public:
    static size_t floatsNeeded(float sampleRate);
    void init(float sampleRate, float* memory);
    void clear(); // as after init()
    bool sleeping() const { return quiet_ > 400; }
    // Writes only the reverberation. `send` scales left + right on the way in.
    void process(const float* l, const float* r, float send, float time, float tone, float* outL, float* outR);

private:
    static constexpr int kLines = 10;
    int length_[kLines] = {};
    Line line_[kLines];
    float sampleRate_ = 44100.0f, scale_ = 1.0f;
    bool stale_ = true; // some of the lines are
    Lfo slow_, slower_;
    Ramp send_, time_;
    float lp1_ = 0.0f, lp2_ = 0.0f;
    int quiet_ = 1000;
};

// Four all-passes for each side: smears transients.
class Diffuser
{
public:
    static size_t floatsNeeded(float sampleRate);
    void init(float sampleRate, float* memory);
    void clear() { amount_.now = 0.0f; } // the lines are cleared when they are next needed
    void process(float* l, float* r, float amount);

private:
    int length_[8] = {};
    Line line_[8];
    bool stale_ = true; // some of them are
    Ramp amount_, in_;
};

// Two read heads that move through a short window at another speed, crossfaded: shifts the pitch of anything that is
// read at a given delay.
struct ShiftWindow
{
    struct Stretch
    {
        int from, frames;
        float sizeA, sizeB;     // each head's window
        float offsetA, offsetB; // how much closer to the record head than the delay asks, at `from`
    };
    float phase = 0.0f; // 0 .. 1
    float sizeA = 0.0f, sizeB = 0.0f; // a head takes a new size when it jumps back, unheard; 0: at once
    Stretch stretch[3];
    int stretches = 0;
    alignas(16) float a[kBlock + kPad], b[kBlock + kPad]; // the two heads' levels
    void move(float ratio, float window);
};

// How much of a pitch shift may come in or go out in one block.
constexpr float kShiftFade = 0.125f;

// Shifts the pitch of a signal, for the looping delay.
class PitchShifter
{
public:
    static constexpr int kFrames = 4096;
    static size_t wordsNeeded() { return Tape::wordsNeeded(2 * kFrames); }
    void init(float sampleRate, int16_t* memory);
    void clear();
    void process(float* l, float* r, float ratio, float size, float mix, bool dither);

private:
    Tape tape_;
    ShiftWindow window_;
    float scale_ = 1.0f, size_ = 2047.0f, mix_ = 0.0f;
    float ahead_ = 0.0f; // how much further back the heads stay, so that a block at a high pitch does not pass the record head
    bool used_ = true; // since its memory was wiped
};

// Wow and flutter: a delay of a few milliseconds that never quite stands still.
class TapeMachine
{
public:
    void init(float sampleRate);
    void clear(); // what is on its way through
    void process(float* l, float* r, float amount, Random& random);

private:
    static constexpr int kFrames = 512;
    float line_[2][kFrames] = {};
    static constexpr int kFill = kFrames / kBlock;
    int filled_ = 0; // blocks in the line: it is heard once it is full
    int at_ = 0;
    Lfo drift_, wow_, flutter_;
    float driftSpeed_ = 0.125f, hertz_ = 1.0f / 44100.0f, scale_ = 1.0f, tone_ = 0.6f;
    Ramp delay_, mix_;
    float lp_[2] = {};
};

} // namespace cirrus
