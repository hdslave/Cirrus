// SPDX-License-Identifier: MIT
//
// Two ways of playing the recording in one piece: a delay that loops while the recording is frozen, and a time
// stretcher that keeps splicing windows together where the waves fit best. Both follow the first module.
#pragma once

#include "tape.h"
#include "triggers.h"

namespace cirrus
{

class Looper
{
public:
    void init(float sampleRate);
    void reset();
    // `ratio` only matters while frozen and not synced: otherwise the pitch is shifted afterwards.
    // `clocked`: the seeds are ticks of the song, which may be further apart than the tape is long.
    void render(const Tape& tape, bool frozen, bool clocked, float position, float size, float ratio, const uint8_t* seeds, float* l,
                float* r, Triggers& starts);
    bool synced() const { return synced_; }
    int places(const Tape& tape, float* place, float* level) const; // for the screen

private:
    struct Voice
    {
        int position = 0;
        uint32_t phase = 0;
        int32_t step = 0;
        float level = 0.0f, slope = 0.0f; // per frame
    };
    void leave(float fade); // the voice that plays now fades out from here
    void playVoice(const Tape& tape, Voice& v, int at, int frames, float* l, float* r);

    Voice now_, tail_[3];
    double delay_ = 0.0, phase_ = 0.0, duration_ = 0.0, point_ = 0.0;
    int tap_ = 0, sinceTap_ = 0;
    float fade_ = 88.0f, slew_ = 0.0f;
    bool synced_ = false, frozen_ = false, fresh_ = true;
};

class Stretcher
{
public:
    void init(float sampleRate);
    void reset();
    void render(const Tape& tape, bool frozen, float position, float size, float semitones, const uint8_t* seeds, float* l,
                float* r);
    int places(const Tape& tape, float* place, float* level) const;

private:
    static constexpr int kBits = 1664, kWords = kBits / 32;

    struct Window
    {
        int position = 0; // where it reads next, see Run
        uint32_t phase = 0;
        int32_t step = 65536;
        float at = 2.0f, slope = 0.0f; // 0 .. 1 rising, 1 .. 2 falling
        bool renewed = true;
        bool done() const { return at >= 2.0f; }
    };
    void schedule(const Tape& tape, Window& w, bool frozen, int k);
    void work(const Tape& tape, int budget);
    int bestMatch() const;

    Window window_[3]; // two in turn, and what is left of one that had to go early
    float longest_ = 4096.0f, scale_ = 1.0f;
    int size_ = 2048;
    float position_ = 0.0f, pitch_ = 0.0f, smooth_ = 0.0f, sizeKnob_ = 0.5f, ratio_ = 1.0f;
    float rise_ = 1.0f, riseStep_ = 0.5f;
    int sinceSeed_ = 0;

    // The search for the best place to splice, spread over the time until it is needed.
    enum Stage : uint8_t { kLoadSource, kLoadTarget, kCompare, kIdle };
    Stage stage_ = kIdle;
    int source_ = 0, target_ = 0, compared_ = 0; // places in the tape
    int32_t stride_ = 65536;
    int bits_ = 0, cursor_ = 0, best_ = 0, budget_ = 0;
    uint32_t bestScore_ = 0;
    alignas(16) uint32_t sourceBits_[kWords + 4] = {};
    alignas(16) uint32_t targetBits_[2 * kWords + 8] = {};
};

} // namespace cirrus
