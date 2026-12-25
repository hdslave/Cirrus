// SPDX-License-Identifier: MIT
//
// The first module's phase vocoder: the sound is taken apart into 2,032 partials, four times per window; their levels
// are kept in seven textures that can be frozen, moved, warped, shifted and quantised, and the sound is put together
// again from those. One frame's work is cut into about a hundred small pieces for each side, spread evenly over the time
// until the next frame. The sound does not depend on when a piece is done: what a frame takes from outside, its settings
// and its random numbers, it takes in fixed blocks.
#pragma once

#include "common.h"

#include <atomic>
#include <utility>

namespace cirrus
{

class Spectral
{
public:
    static constexpr int kSize = 4096, kHop = kSize / 4, kRing = kSize + kHop, kHalf = kSize / 2;
    static constexpr int kBins = kHalf - 16, kTextures = 7;
    static constexpr int kDelay = kRing; // frames from input to output

    struct Settings
    {
        float position, size, semitones, density, texture;
        bool frozen, glitch, stereo;
    };

    static size_t floatsNeeded();
    void init(float* memory);
    void reset(); // takes no time: the memory is wiped bit by bit in the first blocks that are played
    // One block in, one block out (replacing what is there).
    void process(const float* l, const float* r, const Settings& s, Random& random, float* outL, float* outR);

    // The textures and how fast each partial turns, for saving: kTextures * kHalf levels and kHalf steps for each side.
    // While blank() they hold nothing, whatever is in their memory.
    const float* textures(int side) const { return side_[side].texture; }
    const uint16_t* turns(int side) const { return side_[side].turn; }
    bool blank(int side) const { return blank_[side].load(std::memory_order_acquire); }
    static constexpr int textureFloats() { return kTextures * kHalf; }
    // Swaps them for others of the same size.
    void exchange(int side, float*& texture, uint16_t*& turn);
    bool listens() const { return ! now_.frozen; } // whether its textures may still change
    // The levels of the last frame, for the screen; null when there are none.
    const float* levels() const { return wiped_ < kWipes ? nullptr : side_[0].shown; }

private:
    struct Side
    {
        float *analysis, *synthesis, *texture, *magnitude, *shown;
        uint16_t *phase, *turn;
    };
    static constexpr int kSteps = 24;
    static constexpr int kSlots = kHop / kBlock; // blocks for the work of one frame
    static constexpr int kWipes = kSlots;        // blocks for wiping the memory: the first frame starts right after them
    static constexpr int kLater = 6 * (128 + 32 + 8 + 2); // factors of the passes after the first
    enum Draw
    {
        kKeepDraw,
        kGlitchDraw,
        kPhaseDraw,
        kDraws
    };
    void wipe();
    void plan();
    int blockOf(int side, int step) const;
    void draw(int which, Random& random);
    bool open() const;
    void piece(); // does the next piece of work
    void work(Side& c, int step, int part, int parts);
    void finish(int side, int step);

    // Each does its share of the frame: what lies from `from` up to `to`.
    void loadWindow(const Side& c, int from, int to);
    void pass(int n, int stride, const float* xr, const float* xi, float* yr, float* yi, int from, int to) const;
    void lastPass(const float* xr, const float* xi, float* yr, float* yi, int from, int to) const;
    void toPolar(Side& c, int from, int to);
    void keep(Side& c, uint32_t* dice, int from, int to);
    void recall(const Side& c, float* out, int from, int to) const;
    void warp(const float* in, float* out, int from, int to) const;
    void shift(const float* in, float* out, int from, int to);
    void glitch(float* x, Random& random, int part, int from, int to);
    void quantize(Side& c, float* x, int from, int to);
    void setPhases(Side& c, uint32_t* dice, int from, int to);
    void toComplex(int from, int to);
    void toPacked(int from, int to);
    void overlap(const Side& c, int from, int to);

    Side side_[2] = {};
    float *window_ = nullptr, *cos_ = nullptr, *sin_ = nullptr, *first_ = nullptr, *later_ = nullptr, *ramp_ = nullptr;
    float *ar_ = nullptr, *ai_ = nullptr, *br_ = nullptr, *bi_ = nullptr;
    float *levelA_ = nullptr, *levelB_ = nullptr;
    float *level_ = nullptr, *angle_ = nullptr; // which of the two ends up holding this frame's levels; the other: angles
    uint32_t leapFactor_ = 1, leapOffset_ = 0;  // what kBins random numbers in a row do to the generator
    int at_ = 0;            // where the next block goes in the rings
    int frameAt_ = 0;       // where the window that is being worked on starts
    int blocks_ = 0;        // since the last frame started
    int wiped_ = 0;         // blocks since the reset, up to kWipes
    std::atomic<bool> blank_[2] = {};
    int sides_ = 1, sideNow_ = 0, step_ = 0, part_ = 0;
    int parts_[kSteps] = {}, cost_[kSteps] = {}; // of this frame; the cost is that of one part
    int left_ = 0;                               // what is still to do
    bool working_ = false;
    bool warps_ = false, shifts_ = false;
    float curve_[4] = {}; // of the warp
    int32_t scatter_ = 0; // of the phases
    int glitchKind_ = 0;
    bool glitchAsked_ = false;
    float carried_ = 0.0f, factor_ = 1.0f; // from one part of a step to the next
    float norm_ = 0.0f;
    Settings now_ = {}; // the settings of the frame in work
    float ratio_ = 1.0f;
    int drawn_ = 0;                  // of this frame's draws
    int drawAt_[2 * kDraws] = {}, recallAt_[2] = {}; // the block in which each is made, and that in which the textures are read
    struct
    {
        alignas(16) uint32_t keep[4], phase[4];
        Random glitch;
    } dice_[2] = {};
};

} // namespace cirrus
