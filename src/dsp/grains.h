// SPDX-License-Identifier: MIT
//
// Up to 40 short pieces of the recording (or of a wave), each with its own place, speed, envelope and side.
#pragma once

#include "tape.h"
#include "triggers.h"
#include "waves.h"

namespace cirrus
{

// Rise, hold, fall. Each stage is a polynomial in time, so four frames are worked out at once.
struct GrainEnvelope
{
    enum Stage : uint8_t { kRise, kHold, kFall, kDone };
    Stage stage = kDone;
    bool steepFall = false; // falls as t^4 rather than in a straight line
    float phase = 0.0f, smooth = 0.0f, last = 0.0f;
    float length[3] = {}, step[3] = {}, bell[3] = {}; // bell: how far a stage is from a straight line, 0 .. 1

    void set(float rise, float hold, float fall);
    // Writes the envelope for `n` frames and 0 up to the next multiple of 4; returns how many frames sound.
    int render(float* out, int n);
};

struct Grain
{
    GrainEnvelope envelope;
    bool wave = false;
    int position = 0; // in the tape, see Run
    uint32_t fraction = 0;
    int32_t step = 65536;
    float ll = 0, lr = 0, rl = 0, rr = 0;
    float steal = 1.0f, stealStep = 0.0f;
    float share = 1.0f; // its level without the note's
    int remaining = 0;
    int kept = 0; // `remaining` while FREEZE holds it
    int done = 0; // frames of the current block already played
    WaveReader reader;
    int crush = 16;

    bool active() const { return envelope.stage != GrainEnvelope::kDone; }
};

class GrainPool
{
public:
    static constexpr int kMost = 40;
    static constexpr int kSafety = 256;         // grains fade out this close to the record head
    static constexpr int kClosest = kBlock + 2 + Tape::kLag; // the nearest delay that only reads what has been written

    void init(float sampleRate);
    void reset();
    int count() const;

    // Where a grain reads, for the screen: 0 at the record head, 1 at the oldest sound. -1 when it is silent.
    float place(const Tape& tape, int index) const;
    float level(int index) const { return grains_[index].envelope.last * grains_[index].steal; }

    // Everything one block needs to know about the tape.
    struct Context
    {
        const Tape* tape;
        bool frozen;
        float* l;
        float* r;
    };

    // --- the second module's grains ---
    struct Shape
    {
        const Spread* time;
        const Spread* size;
        const Spread* shape;
        const Spread* pitch;
        float spread;     // extra stereo width
        bool single;      // a new grain silences the others
        bool waves;       // grains from the waves instead of the tape
        float wavePlace;  // added to TIME
        int bank, crush;
        const float* notes; // semitones to add, one for each new grain in turn
        const float* levels; // and its level
        int noteCount;
    };
    void startShaped(const Context& c, const Trigger& t, const Shape& s, Random& random);
    void tick() { ++sinceStart_; }
    void pass(int frames) { sinceStart_ += frames; }

    // --- the first module's grains ---
    struct Cloud
    {
        float position, size, pitch, density, window, spread;
        bool regular;
        bool start; // one grain now, whatever the density
        int startAt;
        const float* notes;
        const float* levels;
        int noteCount;
    };
    void cloud(const Context& c, const Cloud& s, Random& random, Triggers& starts);
    // The level for this block, so that many grains are no louder than one.
    float cloudGain() const { return cloudGain_ * evenGain_; }

    void play(const Context& c, int until = kBlock);
    // Lets every grain fade out over `frames`.
    void fadeAll(const Context& c, int at, int frames);
    void endBlock(bool cloud);
    // The level for this block, so that many grains in step are not much louder than a few.
    float evenGain() const { return evenGain_; }
    // FREEZE: grains of the waves stay at the level they have, until new ones need their place.
    void hold();
    void release();

private:
    void playGrain(Grain& g, const Context& c, int until);
    void fadeOut(Grain& g, const Context& c, int at, int frames);
    void putAside(const Grain& g);
    void sortAfterStart(const Context& c, int at, bool single);
    static void pan(Grain& g, bool stereo, float pan, float gain);

    // Calls f for every grain that sounds, and forgets those that end. Silent ones cost nothing.
    template <class F> void each(F f)
    {
        for (uint64_t left = live_; left != 0; left &= left - 1)
        {
            const int i = __builtin_ctzll(left);
            f(grains_[i]);
            settle(grains_[i]);
        }
    }
    void settle(const Grain& g)
    {
        const uint64_t bit = uint64_t{1} << (&g - grains_);
        live_ = g.active() ? live_ | bit : live_ & ~bit;
    }

    Grain grains_[kMost];
    uint64_t live_ = 0; // a bit for each grain that sounds
    uint8_t order_[kMost] = {};
    float sampleRate_ = 44100.0f, longest_ = 0.0f, minRise_ = 0.0f, minFall_ = 0.0f;
    int instant_ = 0, preemptive_ = 0, simple_ = 0;
    int sinceStart_ = 1;
    unsigned nextNote_ = 0;

    float sizeHint_ = 0.0f, sinceCloud_ = 0.0f, cloudCount_ = 0.0f, cloudGain_ = 1.0f;
    float together_ = 0.0f, evenGain_ = 1.0f;
};

} // namespace cirrus
