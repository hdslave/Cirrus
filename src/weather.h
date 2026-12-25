// SPDX-License-Identifier: MIT
//
// What moves in the sky. The recording is three banks of clouds at three distances, and what sounds is the wind in front of
// and behind them. All of it goes by the host's clock: the sound comes in blocks and tells its place in steps, and a picture
// that followed those would jerk.
#pragma once

#include "canvas.h"
#include "dsp/engine.h"

namespace cirrus
{

// A random number that belongs to n: 0 .. 1.
double scatter(unsigned n);

class Weather
{
public:
    struct Field // where TIME and SIZE lie in the sky, relative to its corner
    {
        int w = 0, h = 0;
        Rect sun;
    };
    struct Aim // what the panel shows
    {
        int mode = 0;
        bool frozen = false, waves = false;
        float time = 0.0f, size = 0.0f, reverb = 0.0f;
        float tape = 4.0f, piece = 0.0f; // the tape's length in seconds, and how much of it a grain covers
    };
    struct Inks
    {
        uint32_t far, bank, fold, front, edge;
    };

    void open(const Field& field);
    // One step to `now`, in milliseconds. A host without a clock (0) gets the picture that everything settles to.
    void advance(const Engine::View& view, const Aim& aim, uint32_t now);
    bool moving() const { return moving_; }     // another step would change the picture
    uint32_t picture() const { return serial_; } // another number is another picture

    float sunX() const { return sunX_; } // TIME and SIZE as drawn: they glide to a new value
    float sunY() const { return sunY_; }
    float night() const { return night_; } // 0 by day, 1 while everything stands still
    double drift() const { return drift_; } // how far the clouds have come, in tapes
    float band(int i) const { return bands_[i]; }

    // All of these are clipped to r, which has the size of the field.
    void drawFeathers(Canvas& c, const Rect& r, uint32_t ink) const; // REVERB
    void drawFar(Canvas& c, const Rect& r, const Inks& inks) const;
    void drawNear(Canvas& c, const Rect& r, const Inks& inks) const;
    void drawWind(Canvas& c, const Rect& r, uint32_t ink, bool near) const;

private:
    static constexpr int kColumns = Engine::kOverview, kPuffs = kColumns / 2;
    static constexpr int kLanes = 7, kNearLanes = 4; // the last four blow in front of the clouds
    static constexpr int kBins = 66;                 // along the sky
    static constexpr int kSoftest = 7;               // columns to either side

    bool blow(const Engine::View& view, float dt, bool snap); // whether that changed the picture
    float at(const float (&columns)[kColumns], double tape) const;
    float about(float x) const;
    float clear(float x) const;

    Field field_;
    Aim aim_;
    float unit_ = 1.0f, bin_ = 8.0f; // pixels
    uint32_t clock_ = 0, serial_ = 0;
    bool fresh_ = true, moving_ = false;

    double drift_ = 0.0, begin_ = 0.0; // in tapes: how far the clouds have come, and where the recording begins
    uint16_t head_ = 0;
    float sunX_ = 0.0f, sunY_ = 0.0f, night_ = 0.0f;
    float loud_[kColumns] = {}, soft_[kColumns] = {}, bands_[kColumns] = {};
    float gust_[kLanes][kBins] = {};
    float clear_[kBins] = {}; // clear() at each of them
    double breeze_ = 0.0; // seconds of wind
};

} // namespace cirrus
