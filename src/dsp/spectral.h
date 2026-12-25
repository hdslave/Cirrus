// SPDX-License-Identifier: MIT
//
// The first module's phase vocoder: the sound is taken apart into 2,032 partials, four times per window; their levels
// are kept in seven textures that can be frozen, moved, warped, shifted and quantised, and the sound is put together
// again from those. One frame's work is spread evenly over the time until the next.
#pragma once

#include "common.h"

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
    void reset();
    // One block in, one block out (replacing what is there).
    void process(const float* l, const float* r, const Settings& s, Random& random, float* outL, float* outR);

    // The textures and how fast each partial turns, for saving: kTextures * kHalf levels and kHalf steps for each side.
    const float* textures(int side) const { return side_[side].texture; }
    const uint16_t* turns(int side) const { return side_[side].turn; }
    static constexpr int textureFloats() { return kTextures * kHalf; }
    // Swaps them for others of the same size.
    void exchange(int side, float*& texture, uint16_t*& turn)
    {
        std::swap(side_[side].texture, texture);
        std::swap(side_[side].turn, turn);
    }
    bool listens() const { return ! now_.frozen; } // whether its textures may still change
    // The levels of the last frame, for the screen.
    const float* levels() const { return side_[0].shown; }

private:
    struct Side
    {
        float *analysis, *synthesis, *texture, *magnitude, *shown;
        uint16_t *phase, *turn;
    };
    int unit(Random& random); // does one piece of work, returns about what it cost
    int perFrame() const;

    void loadWindow(const Side& c);
    void pass(int n, int stride, const float* xr, const float* xi, float* yr, float* yi) const;
    void lastPass(const float* xr, const float* xi, float* yr, float* yi) const;
    void toPolar(Side& c);
    void keep(Side& c, Random& random);
    void recall(const Side& c, float* out) const;
    void warp(const float* in, float* out) const;
    void shift(const float* in, float* out) const;
    void glitch(float* x, Random& random) const;
    void quantize(float* x) const;
    void setPhases(Side& c, Random& random);
    void toComplex(const Side& c);
    void overlap(const Side& c);

    Side side_[2] = {};
    float *window_ = nullptr, *cos_ = nullptr, *sin_ = nullptr, *first_ = nullptr;
    float *ar_ = nullptr, *ai_ = nullptr, *br_ = nullptr, *bi_ = nullptr;
    float *levelA_ = nullptr, *levelB_ = nullptr;
    int at_ = 0;            // where the next block goes in the rings
    int frameAt_ = 0;       // where the window that is being worked on starts
    int blocks_ = 0;        // since the last frame started
    int step_ = 0, sides_ = 1, credit_ = 0;
    bool working_ = false;
    int glitchKind_ = 0;
    bool glitchAsked_ = false;
    Settings now_ = {};     // the settings of the frame in work
    float ratio_ = 1.0f;
};

} // namespace cirrus
