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
        std::memcpy(data + at, x, sizeof(float) * kBlock);
        if (at < kGuard)
            std::memcpy(data + size + at, x, sizeof(float) * static_cast<size_t>(std::min(kBlock, kGuard - at)));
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
    void clear();
    bool sleeping() const { return quiet_ > 400; }
    // Writes only the reverberation. `send` scales left + right on the way in.
    void process(const float* l, const float* r, float send, float time, float tone, float* outL, float* outR);

private:
    static constexpr int kLines = 10;
    int length_[kLines] = {};
    Line line_[kLines];
    bool stale_ = true; // some of the lines are
    float sampleRate_ = 44100.0f, scale_ = 1.0f;
    Lfo slow_, slower_;
    Ramp send_;
    float lp1_ = 0.0f, lp2_ = 0.0f;
    int quiet_ = 1000;
};

// Four all-passes for each side: smears transients.
class Diffuser
{
public:
    static size_t floatsNeeded(float sampleRate);
    void init(float sampleRate, float* memory);
    void clear() { amount_.now = 0.0f; } // it empties itself before it is heard again
    void process(float* l, float* r, float amount);

private:
    int length_[8] = {};
    Line line_[8];
    bool stale_ = true; // some of them are
    Ramp amount_;
};

// Two read heads that move through a short window at another speed, crossfaded: shifts the pitch of anything that is
// read at a given delay.
struct ShiftWindow
{
    struct Stretch
    {
        int from, frames;
        float offsetA, offsetB; // how much closer to the record head than the delay asks, at `from`
    };
    float phase = 0.0f; // 0 .. 1
    Stretch stretch[3];
    int stretches = 0;
    alignas(16) float a[kBlock + kPad], b[kBlock + kPad]; // the two heads' levels
    void move(float ratio, float window);
};

// Shifts the pitch of a signal, for the looping delay.
class PitchShifter
{
public:
    static constexpr int kFrames = 4096;
    static size_t wordsNeeded() { return Tape::wordsNeeded(2 * kFrames); }
    void init(float sampleRate, int16_t* memory);
    void clear();
    void process(float* l, float* r, float ratio, float size, float mix);

private:
    Tape tape_;
    ShiftWindow window_;
    float scale_ = 1.0f, size_ = 2047.0f;
    bool used_ = true; // since its memory was wiped
};

// Wow and flutter: a delay of a few milliseconds that never quite stands still.
class TapeMachine
{
public:
    void init(float sampleRate);
    void clear(); // what is on its way through; the motor runs on
    void process(float* l, float* r, float amount, Random& random);

private:
    static constexpr int kFrames = 512;
    float line_[2][kFrames] = {};
    int at_ = 0;
    Lfo drift_, wow_, flutter_;
    float driftSpeed_ = 0.125f, hertz_ = 1.0f / 44100.0f, scale_ = 1.0f, tone_ = 0.6f;
    Ramp delay_, mix_;
    float lp_[2] = {};
};

// The end of a sound that is cut off: what was heard last, backwards, while it fades. That keeps its pitch. A held level
// would thump under a bright sound, and a cut would click.
class Ending
{
public:
    static constexpr int kFrames = 4 * kBlock; // 3 ms
    void reset() { *this = Ending(); }
    // The block of the output that is played or made. The four before it are what a fade is made of.
    float* now(int channel) { return out_[channel] + block_ * kBlock; }
    void next() { block_ = block_ < kKept / kBlock - 1 ? block_ + 1 : 0; }
    // The sound ends after n frames of this block. The rest of the block gets the first part of the fade.
    void begin(int n);
    bool sounds() const { return done_ < kFrames; }
    void add(float* l, float* r, int frames); // the next frames of it

private:
    static constexpr int kKept = kFrames + kBlock;
    alignas(16) float out_[2][kKept] = {}, back_[2][kFrames + kPad] = {};
    float bend_[2] = {}, bendStep_ = 1.0f;
    int block_ = 0, done_ = kFrames;
};

} // namespace cirrus
