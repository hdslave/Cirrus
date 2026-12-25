// SPDX-License-Identifier: MIT
//
// The plug-in's page: the modes along the top, the tape as a sky with TIME and SIZE as its sun, the scale under it, a second
// pad or a set of keys that goes with the open tab, the keys to play with, the six encoders of the tab, and the tabs.
#pragma once

#include "canvas.h"
#include "params.h"
#include "weather.h"

#include <sixteen/screen-v1.h>
#include <sixteen/screen.h>

namespace cirrus
{

class Cirrus;

class CirrusScreen
{
public:
    explicit CirrusScreen(Cirrus& plugin) : plugin_(plugin) {}
    void open(int width, int height);
    void close();
    // `now` is the host's clock in milliseconds, or 0 without one.
    uint32_t paint(Canvas& c, bool full, sixteen_screen_rect_t* dirty, uint32_t most, uint32_t now = 0);
    bool touch(int32_t phase, int32_t x, int32_t y);
    bool selectorTurn(int32_t delta);
    bool selectorPush();
    int page() const { return page_; }

    static const sixteen_plugin_screen_t kVersion2;
    static const sixteen_plugin_screen_v1_t kVersion1;

private:
    static constexpr int kSix = 6;
    enum Panel
    {
        kModesPanel,
        kLamp,
        kSky,
        kScale,
        kSide,
        kFreezeKey,
        kSeedKey,
        kButtons,
        kTabs,
        kFirstKnob,
        kPanels = kFirstKnob + kSix
    };
    enum Arm : uint8_t
    {
        kNothing,
        kStore,
        kClear
    };
    // Everything the picture depends on. What a panel shows is compared with what it showed.
    struct Look
    {
        double v[kParams];
        uint8_t page, arm, flags, input, output, seed, blink, filled, drag;
        uint16_t gain;
        int16_t modulator;
        uint32_t starts, slots, sky; // `sky` stands for the whole picture on it
        float sun, night;
    };
    struct Target
    {
        enum Kind : uint8_t
        {
            kNone,
            kMode,
            kPad,    // two parameters by place
            kKnob,   // one parameter, by how far the finger moves
            kChoose, // sets `param` to `value`
            kStep,   // turns `param` on or off
            kSeed,
            kLearn,
            kArm,
            kSlot,
            kTab,
            kBankStep,
            kSlide // one parameter by place
        } kind = kNone;
        int param = -1, other = -1, value = 0;
        Rect area;
    };

    void weather(uint32_t now);
    Look look() const;
    bool differs(int panel, const Look& a, const Look& b) const;
    Rect sidePart(const Look& now) const;
    void draw(Canvas& c, int panel, const Look& v);
    void drawModes(Canvas& c, const Look& v);
    void drawLamp(Canvas& c, const Look& v);
    void drawSky(Canvas& c, const Look& v);
    void drawScale(Canvas& c, const Look& v);
    void drawSide(Canvas& c, const Look& v);
    void drawBank(Canvas& c, Rect w, const Look& v) const;
    void drawFreeze(Canvas& c, const Look& v);
    void drawSeed(Canvas& c, const Look& v);
    void drawButtons(Canvas& c, const Look& v);
    void drawDial(Canvas& c, int i, const Look& v);
    void drawTabs(Canvas& c);
    void drawTrain(Canvas& c, Rect r, const Look& v);
    void drawPad(Canvas& c, Rect r, const Look& v, int px, int py);
    void drawWave(Canvas& c, Rect r, int bank, double place, uint32_t ink, float weight) const;
    Target hit(int x, int y) const;
    Target hitSide(int x, int y) const;
    void act(const Target& t);
    void slide(const Target& t, int x, int y, int phase);
    void endDrag();

    Cirrus& plugin_;
    int width_ = 0, height_ = 0;
    Rect rect_[kPanels], row_; // and the whole row of keys
    static_assert(kPanels <= SIXTEEN_SCREEN_MAX_DIRTY, "each panel is a rectangle of its own");
    bool valid_ = false;
    Look shown_ = {};
    Weather weather_;

    int page_ = kPagePlay;
    uint8_t arm_ = kNothing;
    uint32_t slotChanges_ = 0;

    // The finger
    Target target_;
    bool down_ = false, dragging_ = false, seeding_ = false;
    int startX_ = 0, startY_ = 0;
    double startValue_ = 0.0;
};

} // namespace cirrus
