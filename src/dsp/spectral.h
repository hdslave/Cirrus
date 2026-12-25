// SPDX-License-Identifier: MIT
//
// The first module's phase vocoder: the sound is taken apart into 2,032 partials, four times per window; their levels
// are kept in seven textures that can be frozen, moved, warped, shifted and quantised, and the sound is put together
// again from those. One frame's work is cut into more than a hundred small pieces for each side, spread evenly over the time until
// the next frame. It has its own random numbers, so the sound does not depend on when a piece is done.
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
    void reset(); // takes no time: what is left in memory is not used
    // One block in, one block out (replacing what is there).
    void process(const float* l, const float* r, const Settings& s, float* outL, float* outR);

    // The textures and how fast each partial turns, for saving: kTextures * kHalf levels and kHalf steps for each side.
    // A texture with its bit set in blank() holds nothing, whatever is in its memory.
    const float* textures(int side) const { return side_[side].texture; }
    static constexpr uint32_t kAllBlank = (1u << kTextures) - 1;
    uint32_t blank(int side) const { return blank_[side].load(std::memory_order_acquire); }
    const uint16_t* turns(int side) const { return side_[side].turn; }
    static constexpr int textureFloats() { return kTextures * kHalf; }
    // Swaps them for others of the same size.
    void exchange(int side, float*& texture, uint16_t*& turn)
    {
        std::swap(side_[side].texture, texture);
        std::swap(side_[side].turn, turn);
        blank_[side].store(0, std::memory_order_release);
    }
    // Whether the frame in work still changes the textures. After FREEZE that goes on until the frame is done.
    bool listens() const { return ! now_.frozen; }
    // The levels of the last frame, for the screen.
    const float* levels() const { return side_[0].shown; }

private:
    struct Side
    {
        float *analysis, *synthesis, *texture, *magnitude, *shown;
        // Angles, 65,536 to the turn: of the partials that came in, how far they get from one frame to the next, and the
        // ones they are played at.
        uint16_t *phase, *turn, *own;
        float loudest = 0.0f; // partial of the last second or so, for SHAPE
    };
    static constexpr int kSteps = 26;
    static constexpr int kTuned = kHalf / 2; // partials whose pitch is looked after: up to 11 kHz a few hertz can be heard
    static constexpr int kBegun = 2 * kHop / kBlock; // the first sound comes out after so many blocks
    static constexpr int kLater = 6 * (128 + 32 + 8 + 2); // factors of the passes after the first
    void plan();
    void piece(); // does the next piece of work
    void work(Side& c, int step, int part, int parts);

    // Each does its share of the frame: what lies from `from` up to `to`.
    void loadWindow(const Side& c, int from, int to);
    void pass(int n, int stride, const float* xr, const float* xi, float* yr, float* yi, int from, int to) const;
    void lastPass(const float* xr, const float* xi, float* yr, float* yi, int from, int to) const;
    void toPolar(Side& c, int from, int to);
    void readyTextures(Side& c);
    void keep(Side& c, int from, int to);
    void recall(const Side& c, float* out, int from, int to) const;
    void warp(const float* in, float* out, int from, int to) const;
    void shift(const float* in, float* out, int from, int to) const;
    void glitch(float* x, int part, int from, int to);
    void quantize(Side& c, float* x, int from, int to);
    void turnOn(Side& c, int from, int to);
    void turnMoved(Side& c, int from, int to);
    void lead(Side& c, int from, int to);
    void setPhases(Side& c, int from, int to);
    void toComplex(int from, int to);
    void toPacked(int from, int to);
    void overlap(const Side& c, int from, int to);

    Side side_[2] = {};
    float *window_ = nullptr, *cos_ = nullptr, *sin_ = nullptr, *first_ = nullptr, *later_ = nullptr;
    float *ar_ = nullptr, *ai_ = nullptr, *br_ = nullptr, *bi_ = nullptr;
    float *levelA_ = nullptr, *levelB_ = nullptr;
    float *level_ = nullptr, *angle_ = nullptr; // which of the two ends up holding this frame's levels; the other: angles
    int at_ = 0;            // where the next block goes in the rings
    int frameAt_ = 0;       // where the window that is being worked on starts
    int blocks_ = 0;        // since the last frame started
    int begun_ = 0;         // blocks since the reset, up to kBegun
    int frames_ = 0;        // that were started since then, up to 4
    std::atomic<uint32_t> blank_[2] = {};
    int sides_ = 1, sideNow_ = 0, step_ = 0, part_ = 0;
    int parts_[kSteps] = {}, cost_[kSteps] = {}; // of this frame; the cost is that of one part
    int each_ = 0, credit_ = 0;                  // work to do in each block, and still to do in this one
    bool working_ = false;
    bool warps_ = false, shifts_ = false;
    float curve_[4] = {}; // of the warp
    int32_t scatter_ = 0; // of the phases
    int glitchKind_ = 0;
    bool glitchAsked_ = false;
    float carried_ = 0.0f, factor_ = 1.0f; // from one part of a glitch to the next
    float norm_ = 0.0f;
    Settings now_ = {}; // the settings of the frame in work
    float ratio_ = 1.0f;
    Random random_;
    alignas(16) uint32_t dice_[4] = {};
};

} // namespace cirrus
