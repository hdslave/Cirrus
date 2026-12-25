// SPDX-License-Identifier: MIT
//
// render compares what each panel shows with the current values and repaints only the panels that changed, each clipped
// to its own rectangle, which it then reports as dirty.
#include "screen.h"

#include "cirrus.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cirrus
{

namespace
{
using Ink = uint32_t;
// Warm paper, black, and three colours with one task each: yellow is the sun, which is TIME and SIZE; red is what the right
// window's point and the switches move; blue is the sound. Each is a colour that a 16-bit screen shows without a change.
constexpr Ink kBody = 0xffe7e3d6, kKey = 0xfff7f7ef, kGroove = 0xffb5b2a5, kInk = 0xff181818, kSoft = 0xff636152, kWhite = 0xffffffff,
              kYellow = 0xffffb600, kRed = 0xffd63421, kBlue = 0xff1859a5, kPale = 0xff73aede, kDeep = 0xff083063;
constexpr int kBands = 6;
// The sky by day and, while the recording is frozen, by night: flat bands from the top down, the reverb's feathers, the sun
// or the moon, and the clouds from far to near with their lit edge.
struct Sky
{
    Ink bands[kBands], streak, sun;
    Weather::Inks clouds;
};
constexpr Sky kDay = {{0xff105194, 0xff1859a5, 0xff296db5, 0xff4286c6, 0xff639ed6, 0xff8cbae7}, 0xffbddbf7, kYellow, {0xffa5cbef, 0xffc6dff7, 0xffd6e7f7, 0xffe7f3ff, kWhite}};
constexpr Sky kNight = {{0xff080c21, 0xff101429, 0xff182039, 0xff212c52, 0xff31416b, 0xff425584}, 0xff738ab5, 0xfff7ebbd, {0xff52699c, 0xff7b8ebd, 0xff8c9ece, 0xffa5b6de, 0xffcedbf7}};

const char* const kModeCaps[kModes] = {"grain", "delay", "swarm", "stretch", "loop", "spectral"};
const char* const kTabNames[kPages] = {"play", "random", "space", "seed", "input", "mod", "route"};
const char* const kModCaps[kModShapes] = {"off", "sine", "triangle", "rise", "fall", "square", "steps", "smooth", "follow"};
const char* const kCharacterCaps[kCharacters] = {"clean", "12-bit", "tape", "worn"};
constexpr int kSlop = 25;

// Every row stands on the same six columns, one for each encoder. In a column, signs and dials share a middle, and words
// share a left edge.
constexpr int kColumn = 130, kMargin = 8, kSignAt = 30, kWordAt = 57, kWordsWide = 70;

// What TIME, SIZE, DENSITY and SHAPE are in each mode, in a word.
const char* const kRoles[kModes][4] = {{"place", "length", "rate", "envelope"},  {"multiple", "", "time", "tremolo"},
                                       {"place", "length", "overlap", "window"}, {"place", "window", "diffusion", "filter"},
                                       {"delay", "loop", "diffusion", "filter"}, {"texture", "warp", "smear", "crush"}};
const char* role(int mode, int param)
{
    switch (param)
    {
    case pTime: return kRoles[mode][0];
    case pSize: return kRoles[mode][1];
    case pDensity: return kRoles[mode][2];
    case pShape: return kRoles[mode][3];
    default: return "";
    }
}

Ink mix(Ink a, Ink b, int amount)
{
    const unsigned t = static_cast<unsigned>(std::clamp(amount, 0, 256));
    auto channel = [=](unsigned mask) { return (((a & mask) * (256 - t) + (b & mask) * t) >> 8) & mask; };
    return 0xff000000 | channel(0xff00ff) | channel(0xff00);
}

// Between day (0) and night (1)
Sky dusk(float night)
{
    if (night <= 0.0f || night >= 1.0f)
        return night > 0.0f ? kNight : kDay;
    const int t = static_cast<int>(256.0f * night);
    auto between = [t](Ink a, Ink b) { return mix(a, b, t); };
    Sky s;
    for (int i = 0; i < kBands; ++i)
        s.bands[i] = between(kDay.bands[i], kNight.bands[i]);
    s.streak = between(kDay.streak, kNight.streak);
    s.sun = between(kDay.sun, kNight.sun);
    const Weather::Inks &a = kDay.clouds, &b = kNight.clouds;
    s.clouds = {between(a.far, b.far), between(a.bank, b.bank), between(a.fold, b.fold), between(a.front, b.front), between(a.edge, b.edge)};
    return s;
}

Rect inset(Rect r, int dx, int dy) { return {r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy}; }
// Cell (i, j) of a grid of n by m with gaps.
Rect cell(Rect r, int i, int n, int j = 0, int m = 1, int gap = 6)
{
    const int x0 = r.x + (r.w + gap) * i / n, x1 = r.x + (r.w + gap) * (i + 1) / n - gap;
    const int y0 = r.y + (r.h + gap) * j / m, y1 = r.y + (r.h + gap) * (j + 1) / m - gap;
    return {x0, y0, x1 - x0, y1 - y0};
}

float F(int v) { return static_cast<float>(v); }
float F(double v) { return static_cast<float>(v); }

// Words stand on a line that they share with their neighbours: `line` is where they stand. They get smaller when they do not fit.
int say(Canvas& c, int x, int line, const char* s, int height, Ink ink, int most = 999)
{
    while (height > 8 && Canvas::textWidth(s, height) > most)
        --height;
    c.text(x, line - height, s, height, ink);
    return x + Canvas::textWidth(s, height);
}

// Names are written small, as on the body; numbers and their units stay as they are.
struct Small
{
    char s[32];
    explicit Small(const char* from)
    {
        size_t i = 0;
        for (; from[i] && i + 1 < sizeof s; ++i)
            s[i] = from[i] >= 'A' && from[i] <= 'Z' ? static_cast<char>(from[i] + 32) : from[i];
        s[i] = 0;
    }
    operator const char*() const { return s; }
};

int choice(double v) { return static_cast<int>(v + 0.5); }

// A square key: its word stands at the left, on the line of its row. Dark where one of a group is chosen.
void key(Canvas& c, Rect r, const char* name, bool on, int height, Ink lit = kInk, Ink off = kKey)
{
    c.fill(r, on ? lit : off);
    say(c, r.x + kMargin, r.y + (r.h + height) / 2 - 1, name, height, on ? kWhite : kInk, r.w - kMargin - 2);
}

// An empty place: its outline, and nothing in it.
void outline(Canvas& c, Rect r, Ink line)
{
    c.fill(r, line);
    c.fill(inset(r, 2, 2), kBody);
}

// An arrowhead with its tip at x, y.
void tip(Canvas& c, float x, float y, float dx, float dy, float length, float half, Ink ink)
{
    const float bx = x - dx * length, by = y - dy * length;
    const float p[3][2] = {{x, y}, {bx - dy * half, by + dx * half}, {bx + dy * half, by - dx * half}};
    c.convex(p, 3, ink);
}

// Lines between points, in a box around x, y.
void path(Canvas& c, float x, float y, const float (*p)[2], int n, Ink ink, float weight)
{
    for (int i = 1; i < n; ++i)
        c.stroke(x + p[i - 1][0], y + p[i - 1][1], x + p[i][0], y + p[i][1], ink, weight);
}

// What each mode does to a tone, as a sign about 20 wide around x, y.
void sign(Canvas& c, int mode, float x, float y, Ink ink, float s = 1.0f, bool colours = false)
{
    switch (mode)
    {
    case kGrain:
    {
        // A round tone, cut into slices
        const Rect before = c.clip();
        for (int i = 0; i < 4; ++i)
        {
            c.setClip(Rect{static_cast<int>(x + (5.0f * F(i) - 9.0f) * s), before.y, std::max(1, static_cast<int>(3.0f * s + 0.3f)), before.h}.intersect(before));
            c.disc(x, y, 9.0f * s, ink);
        }
        c.setClip(before);
        break;
    }
    case kDelay:
        // A sound and its echoes
        for (int i = 0; i < 4; ++i)
        {
            static constexpr float kHigh[4] = {17.0f, 12.0f, 8.0f, 4.0f};
            const int h = static_cast<int>(kHigh[i] * s + 0.5f), floor = static_cast<int>(y + 8.5f * s + 0.5f);
            c.fill({static_cast<int>(x + (5.0f * F(i) - 9.0f) * s), floor - h, std::max(1, static_cast<int>(3.0f * s + 0.3f)), h}, ink);
        }
        break;
    case kSwarm:
        // Many at once, no two alike
        for (const auto& p : {std::array<float, 3>{-7.6f, 2.6f, 1.9f}, {-3.6f, -3.0f, 2.6f}, {0.4f, 3.4f, 3.2f}, {2.6f, -6.6f, 1.6f}, {6.2f, -1.6f, 2.7f},
                              {7.4f, 5.6f, 1.6f}, {-4.6f, 7.4f, 1.5f}})
            c.disc(x + p[0] * s, y + p[1] * s, p[2] * s, ink);
        break;
    case kStretch:
        // Pulled apart
        c.stroke(x - 5.0f * s, y, x + 5.0f * s, y, ink, 2.8f * s);
        tip(c, x - 11.0f * s, y, -1.0f, 0.0f, 7.0f * s, 6.0f * s, ink);
        tip(c, x + 11.0f * s, y, 1.0f, 0.0f, 7.0f * s, 6.0f * s, ink);
        break;
    case kLoop:
        // Round and round
        c.arc(x, y + 1.5f * s, 6.8f * s, 0.20f, 0.98f, ink, 2.6f * s);
        tip(c, x + 6.0f * s, y - 5.3f * s, 1.0f, 0.0f, 7.0f * s, 5.0f * s, ink);
        break;
    default:
    {
        // A prism: white goes in, colours come out
        const float p[3][2] = {{x - 1.0f * s, y - 8.0f * s}, {x + 7.0f * s, y + 7.0f * s}, {x - 9.0f * s, y + 7.0f * s}};
        c.convex(p, 3, ink);
        c.stroke(x - 13.0f * s, y + 2.0f * s, x - 4.0f * s, y - 1.0f * s, ink, 2.0f * s);
        for (int i = 0; i < 3; ++i)
            c.stroke(x + (4.6f + 1.4f * F(i)) * s, y - (2.6f - 2.4f * F(i)) * s, x + 14.0f * s, y - (6.4f - 5.4f * F(i)) * s, colours ? (i == 0 ? kRed : i == 1 ? kYellow : kPale) : ink, 2.4f * s);
        break;
    }
    }
}

// Ice: what FREEZE makes of the tape.
void crystal(Canvas& c, float x, float y, Ink ink)
{
    static constexpr float kArms[3][2] = {{0.0f, 9.0f}, {7.8f, 4.5f}, {7.8f, -4.5f}};
    for (const auto& a : kArms)
        c.stroke(x - a[0], y - a[1], x + a[0], y + a[1], ink, 2.6f);
}

// How high a grain's envelope is at t = 0 .. 1, for the picture.
double envelope(int mode, double shape, double t)
{
    if (mode == kSwarm)
    {
        const double window = std::min(shape * 1.3333, 1.0);
        const double rise = window < 0.49 ? window + 0.01 : 0.5;
        const double x = std::min({t / rise, (1.0 - t) / rise, 1.0});
        const double soft = std::max(0.0, (window - 0.5) * 2.0);
        return x + (x * x * (3.0 - 2.0 * x) - x) * soft;
    }
    const double hold = std::max(1.0 - 3.0 * shape, 0.0);
    double s = std::max((shape - 1.0 / 3.0) * 1.5, 0.0);
    if (s < 0.5)
        s = 4.0 * s * s * s;
    const double fall = (1.0 - s) * (1.0 - hold);
    if (t < s)
        return t / s;
    if (t < s + hold || fall <= 0.0)
        return 1.0;
    const double x = 1.0 - (t - s - hold) / fall;
    return x * x;
}

double characterSeconds(int character, int length)
{
    static constexpr double kAuto[kCharacters] = {4.0, 8.0, 10.7, 16.0};
    static constexpr double kFixed[kBufferLengths] = {0.0, 1.0, 2.0, 4.0, 8.0, 16.0};
    return length == kAutoLength ? kAuto[character] : kFixed[length];
}

void seconds(char* out, size_t size, double s)
{
    std::snprintf(out, size, s < 0.0995 ? "%.0f ms" : s < 9.995 ? "%.2f s" : "%.1f s", s < 0.0995 ? s * 1000.0 : s);
}

// How much of the tape a grain or a loop covers.
struct Span
{
    double all = 4.0, seconds = 0.0; // the tape's length, and the piece's or 0
    bool delaying = false, reverse = false;
};
Span spanOf(const double* v, bool frozen)
{
    Span s;
    const int mode = choice(v[pMode]);
    const double size = v[pSize];
    s.all = characterSeconds(choice(v[pCharacter]), choice(v[pBuffer])) * (v[pChannels] > 0.5 ? 2.0 : 1.0);
    s.delaying = mode == kDelay || (mode == kGrain && size > 0.99);
    if (mode == kGrain && ! s.delaying)
    {
        s.reverse = size < 1.0 / 3.0;
        const double third = size * 3.0;
        const double shortness = std::min(1.0, 1.025 * (s.reverse ? third * (2.0 - third) : 1.0 - 1.5 * (size - 1.0 / 3.0)));
        s.seconds = 4.0 * std::exp2(-9.0 * shortness);
    }
    else if (mode == kSwarm)
        s.seconds = 0.032 * std::exp2(4.0 * size);
    else if (mode == kLoop && frozen)
        s.seconds = (0.01 + 0.99 * size * size * size) * s.all;
    return s;
}
} // namespace

// ---- Where things are -------------------------------------------------------------------------------------------

namespace
{
Rect modeTab(Rect r, int i) { return cell(r, i, kModes, 0, 1, 0); }
Rect pageTab(Rect r, int i) { return cell(r, i, kPages, 0, 1, 0); }

// Two windows stand on one black beam. In each, one value goes across and the other goes up, each with its name at the edge.
Rect glass(Rect side) { return {side.x + side.w * 4 / 264, side.y, side.w - side.w * 4 / 264, side.h * 108 / 126}; }
Rect beam(Rect side) { return {side.x, side.y + side.h * 108 / 126, side.w, side.h - side.h * 108 / 126}; }
Rect sunArea(Rect sky) { return {sky.x + 44, sky.y + 14, sky.w - 60, sky.h - 28}; }
Rect padHandle(Rect side)
{
    const Rect g = glass(side);
    return {g.x + 40, g.y + 14, g.w - 56, g.h - 28};
}

enum Button
{
    kFreezeButton,
    kSeedButton,
    kTriggerButton,
    kArmButton = kTriggerButton + kTriggerSources,
    kSlotButton,
    kAllButtons = kSlotButton + Cirrus::kSlots
};
Rect buttonRect(Rect r, int i)
{
    // In 780ths of the width. FREE, CLOCK and HAND touch: they are one key with three places. The keys to play with are round,
    // and the whole column answers.
    static constexpr short kX[kAllButtons][2] = {{0, 130},  {130, 130}, {268, 81}, {349, 81}, {430, 82},
                                                 {528, 56}, {587, 44},  {634, 44}, {681, 44}, {728, 44}};
    const int x0 = r.x + kX[i][0] * r.w / 780, x1 = r.x + (kX[i][0] + kX[i][1]) * r.w / 780;
    const int gap = i < kTriggerButton ? 0 : 3;
    return {x0, r.y + gap, x1 - x0, r.h - 2 * gap};
}

// The panes of the right window for each tab, with 2 px between them.
Rect characterButton(Rect r, int i) { return cell(glass(r), i & 1, 2, i >> 1, 2, 2); }
Rect divisionButton(Rect r, int i) { return cell(glass(r), i % 5, 5, i / 5, 3, 2); }
Rect sourceButton(Rect r, int i) { return cell(glass(r), i, kSources, 0, 3, 2); }
Rect waveArea(Rect r)
{
    const Rect g = glass(r), a = cell(g, 0, 3, 1, 3, 2), b = cell(g, 1, 3, 2, 3, 2);
    return a.unite(b);
}
Rect listenButton(Rect r)
{
    const Rect g = glass(r);
    return cell(g, 2, 3, 1, 3, 2).unite(cell(g, 2, 3, 2, 3, 2));
}
// In 260ths: as wide as their words need.
Rect shapeButton(Rect r, int i)
{
    static constexpr short kX[4] = {0, 77, 166, 262};
    const Rect g = glass(r), h = cell(g, 0, 1, i / 3, 3, 2);
    const int x0 = g.x + kX[i % 3] * g.w / 260, x1 = g.x + kX[i % 3 + 1] * g.w / 260 - 2;
    return {x0, h.y, x1 - x0, h.h};
}
Rect routeButton(Rect r, int i, int row = 0)
{
    static constexpr short kX[5] = {0, 63, 142, 196, 260};
    const Rect g = glass(r), h = cell(g, 0, 1, row, 2, 2);
    const int x0 = g.x + kX[i] * g.w / 260, x1 = g.x + kX[i + 1] * g.w / 260;
    return {x0, h.y, x1 - x0 - (i < 3 ? 2 : 0), h.h};
}
Rect routeSlider(Rect r, int i) { return routeButton(r, i, 1); }
Rect modulatorScale(Rect r)
{
    const Rect b = beam(r);
    return {b.x + b.w * 100 / 264, b.y, b.w - b.w * 100 / 264, b.h};
}
constexpr Param kSwitches[4] = {pToTime, pToSize, pToPitch, pToShape};
constexpr Param kAmounts[4] = {pToDensity, pToFeedback, pToMix, pToReverb};
const char* const kSwitchNames[4] = {"time", "size", "pitch", "shape"};
const char* const kAmountNames[4] = {"density", "feedback", "mix", "reverb"};
} // namespace

// ---- What there is to show --------------------------------------------------------------------------------------

void CirrusScreen::open(int width, int height)
{
    width_ = width;
    height_ = height;
    // Laid out for 780 x 285, stretched to whatever the host gives.
    auto place = [&](int x, int y, int w, int h) {
        const int x0 = x * width / 780, y0 = y * height / 285;
        return Rect{x0, y0, (x + w) * width / 780 - x0, (y + h) * height / 285 - y0};
    };
    rect_[kSky] = place(0, 0, 516, 108);
    rect_[kScale] = place(0, 108, 516, 18);
    rect_[kSide] = place(516, 0, 264, 126);
    rect_[kModesPanel] = place(0, 126, 780, 34);
    row_ = place(0, 160, 780, 40);
    rect_[kFreezeKey] = place(0, 160, 130, 40);
    rect_[kSeedKey] = place(130, 160, 130, 40);
    rect_[kButtons] = place(260, 160, 520, 40);
    for (int i = 0; i < kSix; ++i)
        rect_[kFirstKnob + i] = place(kColumn * i, 200, kColumn, 53);
    rect_[kTabs] = place(0, 253, 682, 32);
    rect_[kLamp] = place(682, 253, 98, 32);
    const Rect sun = sunArea(rect_[kSky]);
    weather_.open({rect_[kSky].w, rect_[kSky].h, {sun.x - rect_[kSky].x, sun.y - rect_[kSky].y, sun.w, sun.h}});
    valid_ = false;
    endDrag(); // a new canvas: everything is somewhere else now
    plugin_.screenOpen(true);
    plugin_.suggestPage(static_cast<uint32_t>(page_));
}

void CirrusScreen::close()
{
    endDrag();
    arm_ = kNothing;
    plugin_.screenOpen(false);
}

CirrusScreen::Look CirrusScreen::look() const
{
    Look n{};
    for (uint32_t i = 0; i < kParams; ++i)
        n.v[i] = plugin_.value(i);
    const Engine::View& e = plugin_.view();
    n.page = static_cast<uint8_t>(page_);
    n.arm = arm_;
    n.flags = e.flags.load(std::memory_order_relaxed);
    n.input = static_cast<uint8_t>(e.input.load(std::memory_order_relaxed) / 4);
    n.output = static_cast<uint8_t>(e.output.load(std::memory_order_relaxed) / 4);
    n.seed = seeding_;
    n.drag = dragging_ ? static_cast<uint8_t>(target_.param + 1) : 0;
    n.starts = e.starts.load(std::memory_order_relaxed);
    n.blink = n.starts != shown_.starts;
    n.gain = e.gain.load(std::memory_order_relaxed);
    n.modulator = static_cast<int16_t>(e.modulator.load(std::memory_order_relaxed) / 20);
    n.slots = slotChanges_;
    n.sky = weather_.picture();
    n.sun = weather_.sunX();
    n.night = weather_.night();
    for (int i = 0; i < Cirrus::kSlots; ++i)
        n.filled = static_cast<uint8_t>(n.filled | (plugin_.slot(i).empty() ? 0 : 1 << i));
    return n;
}

bool CirrusScreen::differs(int panel, const Look& a, const Look& b) const
{
    auto change = [&](std::initializer_list<Param> list) {
        for (Param p : list)
            if (a.v[p] != b.v[p])
                return true;
        return false;
    };
    if (a.v[pMode] != b.v[pMode] && (panel <= kSide && panel != kLamp)) // its words and pictures
        return true;
    if (a.drag != b.drag && (panel == kSky || panel == kSide))
        return true;
    if (panel >= kFirstKnob)
    {
        if (a.page != b.page)
            return true;
        const int p = plugin_.indexOf(kPageTable[a.page].params[panel - kFirstKnob]);
        if (a.v[pMode] != b.v[pMode] && *role(choice(a.v[pMode]), p) + *role(choice(b.v[pMode]), p)) // the word under it
            return true;
        if (p == pSize && ((a.flags & 1) != (b.flags & 1) || change({pCharacter, pBuffer, pChannels}))) // its length in seconds
            return true;
        return p >= 0 && a.v[p] != b.v[p];
    }
    switch (panel)
    {
    case kModesPanel: return false; // by the mode alone
    case kLamp: return a.output != b.output;
    case kFreezeKey: return change({pFreeze});
    case kSeedKey: return a.seed != b.seed || a.blink != b.blink;
    case kSky:
        return a.sky != b.sky || (a.flags & 3) != (b.flags & 3) || change({pReverb, pBank, pWave});
    case kScale: return a.sun != b.sun || a.night != b.night || (a.flags & 3) != (b.flags & 3) || change({pTime, pSize, pCharacter, pBuffer, pChannels});
    case kSide:
        if (a.page != b.page)
            return true;
        switch (a.page)
        {
        case kPagePlay: return change({pDensity, pShape, pSize, pFeedback});
        case kPageRandom: return change({pTimeRnd, pPitchRnd});
        case kPageSpace: return change({pCharacter});
        case kPageSeed: return change({pClock, pOverlap, pTrigger});
        case kPageInput: return change({pSource, pBank, pWave, pAutoGain}) || a.input != b.input || a.gain != b.gain || (a.flags & 4) != (b.flags & 4);
        case kPageMod: return change({pModShape}) || a.modulator != b.modulator;
        default: return change({pToTime, pToSize, pToPitch, pToShape, pToDensity, pToFeedback, pToMix, pToReverb});
        }
    case kButtons:
        return change({pTrigger}) || a.arm != b.arm || a.slots != b.slots || a.filled != b.filled;
    case kTabs: return a.page != b.page;
    default: return false;
    }
}

// The part of the side panel to paint again: the scale of the modulator, or the key with the input's level, when nothing else
// changed.
Rect CirrusScreen::sidePart(const Look& now) const
{
    Look before = shown_;
    before.modulator = now.modulator;
    before.input = now.input;
    before.gain = now.gain;
    before.flags = now.flags;
    if (differs(kSide, now, before))
        return rect_[kSide];
    const Rect r = rect_[kSide], k = listenButton(r);
    return page_ == kPageMod ? modulatorScale(r) : Rect{k.x, k.y, k.w, r.y + r.h - k.y};
}

// The sky goes on to this moment.
void CirrusScreen::weather(uint32_t now)
{
    double v[kParams];
    for (uint32_t i = 0; i < kParams; ++i)
        v[i] = plugin_.value(i);
    const uint8_t flags = plugin_.view().flags.load(std::memory_order_relaxed);
    const Span span = spanOf(v, (flags & 1) != 0);
    Weather::Aim aim;
    aim.mode = choice(v[pMode]);
    aim.frozen = (flags & 1) != 0;
    aim.waves = (flags & 2) != 0;
    aim.time = F(v[pTime]);
    aim.size = F(v[pSize]);
    aim.reverb = F(v[pReverb]);
    aim.tape = F(span.all);
    aim.piece = F(span.seconds / span.all);
    weather_.advance(plugin_.view(), aim, now);
    if (weather_.moving())
        plugin_.screenChanged(); // and the next picture
}

uint32_t CirrusScreen::paint(Canvas& c, bool full, sixteen_screen_rect_t* dirty, uint32_t most, uint32_t clock)
{
    plugin_.screenRendered(); // from here on, a change asks for a new render
    if (most == 0)
    {
        // No room to report a rectangle: paint nothing, so that no pixel changes unreported.
        if (full)
            valid_ = false;
        return 0;
    }
    if (c.width() != width_ || c.height() != height_)
        open(c.width(), c.height());
    weather(clock);
    const Look now = look();
    full = full || ! valid_;
    const Rect whole = {0, 0, c.width(), c.height()};
    Rect painted[kPanels];
    uint32_t count = 0;
    if (full)
    {
        c.setClip(whole);
        c.fill(whole, kBody);
    }
    for (int p = 0; p < kPanels; ++p)
    {
        if (! full && ! differs(p, now, shown_))
            continue;
        const Rect r = (p == kSide && ! full ? sidePart(now) : rect_[p]).intersect(whole);
        if (r.empty())
            continue;
        c.setClip(r); // a panel cannot paint outside its own rectangle
        draw(c, p, now);
        painted[count++] = r;
    }
    shown_ = now;
    valid_ = true;

    auto out = [](const Rect& r) {
        return sixteen_screen_rect_t{static_cast<int16_t>(r.x), static_cast<int16_t>(r.y), static_cast<uint16_t>(r.w),
                                     static_cast<uint16_t>(r.h)};
    };
    if (full)
    {
        dirty[0] = out(whole);
        return 1;
    }
    if (count > most)
    {
        Rect all;
        for (uint32_t i = 0; i < count; ++i)
            all = all.unite(painted[i]);
        dirty[0] = out(all);
        return 1;
    }
    for (uint32_t i = 0; i < count; ++i)
        dirty[i] = out(painted[i]);
    return count;
}

void CirrusScreen::draw(Canvas& c, int panel, const Look& v)
{
    if (panel != kSky && panel != kScale)
        c.fill(rect_[panel], kBody);
    switch (panel)
    {
    case kModesPanel: drawModes(c, v); break;
    case kLamp: drawLamp(c, v); break;
    case kSky: drawSky(c, v); break;
    case kScale: drawScale(c, v); break;
    case kSide: drawSide(c, v); break;
    case kFreezeKey: drawFreeze(c, v); break;
    case kSeedKey: drawSeed(c, v); break;
    case kButtons: drawButtons(c, v); break;
    case kTabs: drawTabs(c); break;
    default: drawDial(c, panel - kFirstKnob, v); break;
    }
}

// ---- The panels -------------------------------------------------------------------------------------------------

// The chosen mode hangs from the beam.
void CirrusScreen::drawModes(Canvas& c, const Look& v)
{
    const int mode = choice(v.v[pMode]);
    for (int i = 0; i < kModes; ++i)
    {
        const Rect t = modeTab(rect_[kModesPanel], i);
        const bool on = i == mode;
        if (on)
            c.fill(t, kInk);
        sign(c, i, F(t.x + kSignAt), F(t.y) + 0.5f * F(t.h) - 0.5f, on ? kWhite : kInk, 1.0f, true);
        say(c, t.x + kWordAt, t.y + t.h / 2 + 5, kModeCaps[i], 13, on ? kWhite : kInk);
    }
}

// The name, under the words of the last column, and a lamp that glows with the sound.
void CirrusScreen::drawLamp(Canvas& c, const Look& v)
{
    const Rect r = rect_[kLamp];
    c.fill({r.x, r.y, r.w, 2}, kInk);
    const float x = F(r.x) + 13.0f, y = F(r.y) + 0.5f * F(r.h) + 1.0f;
    c.disc(x, y, 6.0f, kInk);
    c.disc(x, y, 4.2f, mix(kBody, kRed, std::min(256, v.output * 9)));
    say(c, r.x + 25, r.y + r.h / 2 + 6, "cirrus", 15, kInk);
}

void CirrusScreen::drawWave(Canvas& c, Rect r, int bank, double place, uint32_t ink, float weight) const
{
    WaveReader w;
    w.place(bank, static_cast<float>(place));
    constexpr int kMost = 512, kStep = 2;
    float y[kMost], half[kMost];
    const int n = std::min(r.w / kStep + 1, kMost);
    const float mid = F(r.y) + 0.5f * F(r.h), high = 0.46f * F(r.h);
    auto level = [&](int i) {
        const float at = 2.0f * F(i) / F(n - 1); // two cycles
        return mid - high * clampf(w.read(at - F(static_cast<int>(at))), -1.0f, 1.0f);
    };
    float before = level(0), now = before;
    for (int i = 0; i < n; ++i)
    {
        // As high as it is on either side: a jump is an upright.
        const float next = i + 1 < n ? level(i + 1) : now;
        const float top = std::min({before, now, next}), low = std::max({before, now, next});
        y[i] = 0.5f * (top + low);
        half[i] = 0.5f * (low - top + weight);
        before = now;
        now = next;
    }
    c.ribbon(F(r.x), F(kStep), y, half, n, ink);
}

void CirrusScreen::drawSky(Canvas& c, const Look& v)
{
    const Rect r = rect_[kSky], in = sunArea(r);
    const int mode = choice(v.v[pMode]), ground = r.y + r.h;
    const bool waves = (v.flags & 2) != 0;
    const Sky sky = dusk(v.night);

    // The edges of the bands are SIZE at 100, 75, 50, 25 and 0 %.
    for (int i = 0; i < kBands; ++i)
    {
        const int from = i ? in.y + (in.h - 1) * (i - 1) / 4 : r.y, to = i < kBands - 1 ? in.y + (in.h - 1) * i / 4 : ground;
        c.fill({r.x, from, r.w, to - from}, sky.bands[i]);
    }
    if (v.night > 0.7f)
        for (unsigned i = 0; i < 14; ++i)
            c.fill({in.x + static_cast<int>(scatter(i * 19 + 2) * in.w), r.y + 7 + static_cast<int>(scatter(i * 7 + 40) * r.h * 0.42), 2, 2}, sky.clouds.edge);
    weather_.drawFeathers(c, r, sky.streak);

    if (mode == kSpectral)
    {
        // The spectrum stands on the ground, low to high.
        const int n = (r.w - 40) / 8;
        for (int i = 0; i < n; ++i)
        {
            const int k = i * Engine::kOverview / n;
            const float h = weather_.band(k) * F(r.h - 26);
            if (h < 1.0f)
                continue;
            const int x = r.x + 26 + 8 * i, top = ground - static_cast<int>(h);
            c.setClip({r.x, r.y, r.w, top - r.y}); // the round end; the bar covers its lower half
            c.pill(F(x), F(x + 5), F(ground) - h, 2.5f, sky.clouds.fold);
            c.setClip(r);
            c.fill({x, top, 5, ground - top}, sky.clouds.fold);
        }
    }
    else if (waves)
        // Written in the sky
        drawWave(c, {r.x + 26, r.y + 16, r.w - 34, r.h - 32}, choice(v.v[pBank]), v.v[pWave] + v.v[pTime], kWhite, 4.0f);
    else
    {
        // The recording is a bank of clouds that drifts to the right as it gets older; FREEZE holds it. The wind is what sounds.
        weather_.drawFar(c, r, sky.clouds);
        weather_.drawWind(c, r, sky.streak, false);
        weather_.drawNear(c, r, sky.clouds);
        weather_.drawWind(c, r, kWhite, true);
    }
    c.textUp(r.x + kMargin, r.y + kMargin + Canvas::textWidth("size", 10), "size", 10, kWhite);

    // The sun, or the moon while everything stands still
    const float x = F(in.x) + weather_.sunX() * F(in.w - 1), y = F(in.y) + weather_.sunY() * F(in.h - 1);
    c.fill({static_cast<int>(x) - 1, static_cast<int>(y), 3, ground - static_cast<int>(y)}, sky.sun);
    if (v.drag == pTime + 1)
        c.arc(x, y, 17.0f, 0.0f, 1.0f, sky.sun, 2.0f);
    c.disc(x, y, 12.0f, mix(sky.sun, kNight.clouds.far, static_cast<int>(256.0f * v.night)));
    if (v.night > 0.0f)
        c.sector(x, y, 12.0f, 0.06f, 0.56f, sky.sun);
}

// The beam under the sky, with a printed scale and a pointer, as on a radio.
void CirrusScreen::drawScale(Canvas& c, const Look& v)
{
    const Rect r = rect_[kScale], in = sunArea(rect_[kSky]);
    const int mode = choice(v.v[pMode]);
    const bool waves = (v.flags & 2) != 0;
    const Ink sun = dusk(v.night).sun;
    const Span span = spanOf(v.v, (v.flags & 1) != 0);
    const double time = v.v[pTime];
    char now[24], end[24];
    int ticks = 10;
    if (mode == kSpectral)
    {
        ticks = 6;
        std::snprintf(now, sizeof now, "%.1f", 1.0 + 6.0 * time);
        std::snprintf(end, sizeof end, "7");
    }
    else if (span.delaying)
    {
        ticks = 15;
        std::snprintf(now, sizeof now, "x %.1f", 1.0 + 15.0 * time);
        std::snprintf(end, sizeof end, "x 16");
    }
    else if (waves)
    {
        std::snprintf(now, sizeof now, "%.0f %%", 100.0 * time);
        std::snprintf(end, sizeof end, "100 %%");
    }
    else
    {
        ticks = span.all > 20.0 ? 16 : span.all > 9.0 ? 11 : 8;
        seconds(now, sizeof now, time * span.all);
        std::snprintf(end, sizeof end, "%.4g s", span.all);
    }
    const int line = r.y + r.h - 4;
    c.fill(r, kInk);
    say(c, r.x + kMargin, line, "time", 10, kWhite);
    for (int i = 0; i <= ticks; ++i)
        c.fill({in.x + (in.w - 1) * i / ticks - 1, r.y, 2, 4}, kGroove);
    const int x = in.x + static_cast<int>(v.sun * F(in.w - 1));
    // How long the piece is
    if (span.seconds > 0.0 && ! waves)
        c.fill(Rect{x, r.y, std::max(2, static_cast<int>(span.seconds / span.all * in.w)), 4}.intersect(r), sun);
    tip(c, F(in.x) + v.sun * F(in.w - 1) + 0.5f, F(r.y), 0.0f, -1.0f, 11.0f, 7.0f, sun);
    const int w = Canvas::textWidth(now, 10), wide = Canvas::textWidth(end, 10), right = r.x + r.w - kMargin;
    const int at = x + 12 + w < right - wide - 8 ? x + 12 : x - 11 - w;
    say(c, at, line, now, 10, kWhite);
    if (at + w < right - wide - 8 && x + 10 < right - wide)
        say(c, right - wide, line, end, 10, kGroove);
}

// What DENSITY and SHAPE do in the mode, behind their point. It stands on the beam.
void CirrusScreen::drawTrain(Canvas& c, Rect in, const Look& v)
{
    const int mode = choice(v.v[pMode]);
    const double d = v.v[pDensity], shape = v.v[pShape];
    const int floor = in.y + in.h, high = in.h;
    auto bar = [&](int x, int w, double height, Ink colour) {
        const int h = static_cast<int>(height * high);
        const int x1 = std::min(x + w, in.x + in.w);
        x = std::max(x, in.x);
        if (h > 0 && x1 > x)
            c.fill({x, floor - h, x1 - x, h}, colour);
    };
    switch (mode)
    {
    case kDelay:
    {
        // Echoes that get weaker, and the tremolo's dips between them.
        const int n = 2 + static_cast<int>(std::min(1.0, std::fabs(d - 0.5) * 2.0) * 14.0);
        const double keep = 0.55 + 0.44 * v.v[pFeedback];
        double level = 1.0;
        for (int i = 0; i < n; ++i, level *= keep)
        {
            const int x = in.x + in.w * i / n;
            const double deep = 1.0 - shape * (i & 1);
            bar(x, 7, level * deep, kBlue);
            if (d > 0.5) // a second tap
                bar(x + static_cast<int>(0.618 * in.w / n), 5, 0.6 * level * deep, kPale);
        }
        break;
    }
    case kStretch:
    case kLoop:
        // The filter's response from left to right, and the haze of the diffusion above it.
        for (int i = 0; i * 8 < in.w; ++i)
        {
            const double octave = 80.0 * i / in.w; // from 20 Hz
            const double low = shape < 0.5 ? 20.0 * shape : 11.0, high1 = shape > 0.5 ? 18.0 * (shape - 0.5) : -1.0;
            const double level = std::exp2(-std::max(0.0, octave - low) * 1.2) * std::exp2(-std::max(0.0, high1 - octave) * 1.2);
            bar(in.x + 8 * i, 5, 0.68 * level, kPale);
            if (d <= 0.01)
                continue;
            const double haze = 0.72 * level + d * 0.28 * scatter(static_cast<unsigned>(i) * 5 + 1);
            c.disc(F(in.x + 8 * i) + 2.5f, F(floor) - F(haze) * F(high) - 3.0f, 2.5f, kBlue);
        }
        break;
    case kSpectral:
        // A spectrum: SHAPE first makes steps of it, then takes its peaks away; DENSITY blurs it.
        for (int i = 0; i * 8 < in.w; ++i)
        {
            const double at = 8.0 * i / in.w;
            double level = (0.25 + 0.75 * scatter(static_cast<unsigned>(i / 2) * 17 + 3)) * (1.0 - 0.75 * at);
            if (shape < 0.48)
            {
                const double steps = 2.0 + 10.0 * shape * 2.0;
                level = std::ceil(level * steps - 0.4) / steps;
            }
            else if (shape > 0.52)
                level = std::min(level, 1.0 - 0.85 * (shape - 0.5) * 2.0);
            level *= 1.0 - 0.7 * d * scatter(static_cast<unsigned>(i) * 41 + 9);
            bar(in.x + 8 * i, 5, level, kBlue);
        }
        break;
    default:
    {
        // The train of grains: how many, how regular, and the shape of each. Where two meet, both colours do.
        const bool random = d > 0.5;
        const double rate = std::min(1.0, std::fabs(d - 0.5) * 2.2);
        const int n = 2 + static_cast<int>(rate * 9.0), wide = std::max(14, in.w / n - 4);
        Skyline odd(in.w, F(in.h)), even(in.w, F(in.h)), both(in.w, F(in.h));
        for (int i = 0; i < n; ++i)
        {
            double at = (i + 0.5) / n;
            if (random)
                at = std::clamp(at + (scatter(static_cast<unsigned>(i) * 31 + 11) - 0.5) * 1.6 / n, 0.05, 0.95);
            const int x0 = std::clamp(static_cast<int>(at * in.w) - wide / 2, 0, std::max(0, in.w - wide));
            for (int x = 0; x <= wide; ++x)
                if (x0 + x >= 0 && x0 + x <= odd.columns)
                    (i & 1 ? odd : even).raise(x0 + x, F(high) * (1.0f - 0.98f * F(envelope(mode, shape, static_cast<double>(x) / wide))));
        }
        for (int x = 0; x <= both.columns; ++x)
            both.top[x] = std::max(odd.top[x], even.top[x]);
        c.banks(in, {{&odd, kPale}, {&even, kBlue}, {&both, kDeep}});
        break;
    }
    }
}

// The point of the right window, with one name along the beam and the other up the side.
void CirrusScreen::drawPad(Canvas& c, Rect r, const Look& v, int px, int py)
{
    const ParamInfo &a = kParamTable[px], &b = kParamTable[py];
    const Rect in = padHandle(r), g = glass(r);
    const float x = F(in.x) + F((v.v[px] - a.min) / (a.max - a.min)) * F(in.w - 1);
    const float y = F(in.y) + F(1.0 - (v.v[py] - b.min) / (b.max - b.min)) * F(in.h - 1);
    say(c, g.x + kMargin, r.y + r.h - 4, Small(a.name), 10, kWhite);
    const Small up(b.name);
    c.textUp(g.x + kMargin, g.y + kMargin + Canvas::textWidth(up, 10), up, 10, kInk);
    if (v.drag == px + 1)
        c.arc(x, y, 16.0f, 0.0f, 1.0f, kRed, 2.0f);
    c.disc(x, y, 11.0f, kRed);
}

namespace
{
// The signs of the modulator's shapes: one turn of each, 18 wide and 12 high.
void modulatorSign(Canvas& c, int shape, float x, float y, Ink ink)
{
    static constexpr float kOff[][2] = {{-9, 0}, {9, 0}};
    static constexpr float kTriangle[][2] = {{-9, 5}, {0, -5}, {9, 5}};
    static constexpr float kRise[][2] = {{-8, 5}, {7, -5}, {7, 5}};
    static constexpr float kFall[][2] = {{-7, 5}, {-7, -5}, {8, 5}};
    static constexpr float kSquare[][2] = {{-9, 5}, {-9, -5}, {0, -5}, {0, 5}, {9, 5}, {9, -5}};
    static constexpr float kSteps[][2] = {{-9, 2}, {-4.5f, 2}, {-4.5f, -5}, {0, -5}, {0, 5}, {4.5f, 5}, {4.5f, -1}, {9, -1}};
    static constexpr float kFollow[][2] = {{-9, 5}, {-6, -5}, {-3.5f, -0.5f}, {0, 2.5f}, {4, 4.3f}, {9, 5}};
    constexpr float kWeight = 2.2f;
    switch (shape)
    {
    case kModOff: return path(c, x, y, kOff, 2, ink, kWeight);
    case kModTriangle: return path(c, x, y, kTriangle, 3, ink, kWeight);
    case kModRampUp: return path(c, x, y, kRise, 3, ink, kWeight);
    case kModRampDown: return path(c, x, y, kFall, 3, ink, kWeight);
    case kModSquare: return path(c, x, y, kSquare, 6, ink, kWeight);
    case kModStep: return path(c, x, y, kSteps, 8, ink, kWeight);
    case kModFollow: return path(c, x, y, kFollow, 6, ink, kWeight);
    default: break;
    }
    // A sine, and a line that wanders without a corner
    float curve[17][2];
    for (int i = 0; i <= 16; ++i)
    {
        const float t = F(i) / 16.0f;
        curve[i][0] = 18.0f * t - 9.0f;
        curve[i][1] = -5.0f * (shape == kModSine ? std::sin(6.2831853f * t) : (0.35f + 0.65f * t) * std::sin(10.2f * t - 0.9f) + 0.25f * (1.0f - t));
    }
    path(c, x, y, curve, 17, ink, kWeight);
}

// The signs of the characters, 28 wide: a smooth wave, the same wave in steps, a cassette, and a cassette that got warm.
void characterSign(Canvas& c, int i, float x, float y, Ink ink)
{
    if (i < 2)
    {
        float p[34][2];
        int n = 0;
        for (int k = 0; k <= 16; ++k)
        {
            // Steps of four hold their height until the next one begins.
            const float at = F(k) / 16.0f, height = -9.0f * std::sin(6.2831853f * (i ? (F(k / 2) + 0.5f) / 8.0f : at));
            if (i && k && (k & 1) == 0 && k < 16)
            {
                p[n][0] = 28.0f * at - 14.0f;
                p[n][1] = p[n - 1][1];
                ++n;
            }
            p[n][0] = 28.0f * at - 14.0f;
            p[n][1] = i && k == 16 ? p[n - 1][1] : height;
            ++n;
        }
        return path(c, x, y, p, n, ink, 2.6f);
    }
    // The worn one is warped, as its pitch is.
    const float warp = i == 3 ? 3.0f : 0.0f;
    float shell[27][2];
    for (int k = 0; k <= 12; ++k)
    {
        const float t = F(k) / 12.0f, bend = warp * std::sin(6.2831853f * t);
        shell[k][0] = shell[25 - k][0] = 26.0f * t - 13.0f;
        shell[k][1] = bend - 8.0f;
        shell[25 - k][1] = bend + 8.0f;
    }
    shell[26][0] = shell[0][0];
    shell[26][1] = shell[0][1];
    path(c, x, y, shell, 27, ink, 2.0f);
    c.disc(x - 6.0f, y - 1.0f + 0.9f * warp, 3.4f, ink);
    c.disc(x + 6.0f, y - 1.0f - 0.9f * warp, 3.4f, ink);
    c.stroke(x - 5.0f, y + 5.0f + 0.5f * warp, x + 5.0f, y + 5.0f - 0.5f * warp, ink, 2.0f);
}
} // namespace

// The bank of waves, with an arrow on either side.
void CirrusScreen::drawBank(Canvas& c, Rect w, const Look& v) const
{
    const bool waves = choice(v.v[pSource]) != kAudio;
    c.fill(w, waves ? kBlue : kGroove);
    drawWave(c, {w.x + 34, w.y + 12, w.w - 68, w.h - 24}, choice(v.v[pBank]), v.v[pWave], kWhite, 3.0f);
    const float mid = F(w.y) + 0.5f * F(w.h);
    tip(c, F(w.x + kMargin), mid, -1.0f, 0.0f, 11.0f, 8.0f, kWhite);
    tip(c, F(w.x + w.w - kMargin), mid, 1.0f, 0.0f, 11.0f, 8.0f, kWhite);
}

void CirrusScreen::drawSide(Canvas& c, const Look& v)
{
    const Rect r = rect_[kSide], g = glass(r), b = beam(r);
    // The beam, and the post between the two windows
    c.fill({r.x, r.y, g.x - r.x, r.h}, kInk);
    c.fill(b, kInk);
    const int line = b.y + b.h - 4, left = g.x + kMargin;
    char t[32];
    switch (page_)
    {
    case kPagePlay:
    {
        c.fill(g, kKey);
        const Rect in = padHandle(r);
        drawTrain(c, {in.x - 12, g.y + 8, g.x + g.w - kMargin - in.x + 12, g.h - 8}, v);
        drawPad(c, r, v, pDensity, pShape);
        break;
    }
    case kPageRandom:
    {
        // How likely each place is, in the holes of a loudspeaker: evenly spread to the right, close to the middle and
        // sometimes far away to the left.
        const Rect in = padHandle(r);
        c.fill(g, kKey);
        auto likely = [](double amount, double from) {
            const double reach = std::max(0.05, amount > 0.0 ? amount : std::min(1.0, -3.0 * amount));
            if (from > reach + 0.06)
                return 0.0;
            return amount > 0.0 ? 1.0 : 1.0 - std::sqrt(std::min(from / reach, 1.0)) * 0.85;
        };
        const int nx = (in.w / 12 + 1) & ~1, ny = (in.h / 12 + 1) & ~1; // so that one row and one column are the middle
        for (int j = 0; j <= ny; ++j)
            for (int i = 0; i <= nx; ++i)
            {
                const double a = likely(v.v[pTimeRnd], std::fabs(2.0 * i / nx - 1.0)), q = likely(v.v[pPitchRnd], std::fabs(2.0 * j / ny - 1.0));
                c.disc(F(in.x) + F(i * in.w) / F(nx), F(in.y) + F(j * in.h) / F(ny), F(1.3 + 3.7 * a * q), a * q > 0.0 ? kBlue : kGroove);
            }
        drawPad(c, r, v, pTimeRnd, pPitchRnd);
        break;
    }
    case kPageSpace:
        for (int i = 0; i < kCharacters; ++i)
        {
            const Rect k = characterButton(r, i);
            const bool on = choice(v.v[pCharacter]) == i;
            c.fill(k, on ? kInk : kKey);
            characterSign(c, i, F(k.x + kSignAt), F(k.y) + 0.5f * F(k.h), on ? kWhite : kInk);
            say(c, k.x + kWordAt, k.y + k.h / 2 + 5, kCharacterCaps[i], 13, on ? kWhite : kInk);
        }
        say(c, left, line, "character", 10, kWhite);
        break;
    case kPageSeed:
        for (int i = 0; choiceText(pClock, i); ++i)
            key(c, divisionButton(r, i), Small(choiceText(pClock, i)), choice(v.v[pClock]) == i, 10, choice(v.v[pTrigger]) == kClock ? kInk : kSoft);
        for (int i = 0; i < 2; ++i)
            key(c, divisionButton(r, 13 + i), Small(choiceText(pOverlap, i)), choice(v.v[pOverlap]) == i, 10, kBlue);
        // Each name under its own keys
        say(c, left, line, "clock", 10, kWhite);
        say(c, divisionButton(r, 13).x + kMargin, line, "overlap", 10, kWhite);
        break;
    case kPageInput:
    {
        const Rect w = waveArea(r), k = listenButton(r);
        if (c.sees(w))
        {
            for (int i = 0; i < kSources; ++i)
                key(c, sourceButton(r, i), Small(choiceText(pSource, i)), choice(v.v[pSource]) == i, 13);
            drawBank(c, w, v);
            std::snprintf(t, sizeof t, "bank %d", choice(v.v[pBank]) + 1);
            say(c, left, line, t, 10, kWhite);
        }
        // Listens for a few seconds and sets the gain. The bar is the level of the input after it.
        const bool learning = (v.flags & 4) != 0;
        c.fill(k, learning ? kRed : kKey);
        say(c, k.x + kMargin, k.y + 24, "listen", 13, learning ? kWhite : kInk);
        const double gain = std::max(v.gain / 100.0, 0.01);
        const Rect bar = {k.x + kMargin, k.y + k.h - 26, k.w - 2 * kMargin, 8};
        const double level = std::min(1.0, v.input * 4 / 255.0 * gain);
        c.fill(bar, learning ? mix(kRed, kInk, 90) : kGroove);
        c.fill({bar.x, bar.y, static_cast<int>(std::sqrt(level) * bar.w), bar.h}, learning ? kWhite : level > 0.98 ? kRed : kBlue);
        std::snprintf(t, sizeof t, "%+.1f dB", 20.0 * std::log10(gain));
        say(c, k.x + kMargin, line, t, 10, v.v[pAutoGain] > 0.5 ? kWhite : kGroove);
        break;
    }
    case kPageMod:
    {
        const int shape = choice(v.v[pModShape]);
        if (c.sees(g))
            for (int i = 0; i < kModShapes; ++i)
            {
                const Rect k = shapeButton(r, i);
                const bool on = shape == i;
                c.fill(k, on ? kInk : kKey);
                modulatorSign(c, i, F(k.x + kMargin + 9), F(k.y) + 0.5f * F(k.h), on ? kWhite : kInk);
                say(c, k.x + kMargin + 25, k.y + k.h / 2 + 4, kModCaps[i], 10, on ? kWhite : kInk);
            }
        if (c.sees({b.x, b.y, modulatorScale(r).x - b.x, b.h}))
            say(c, left, line, "modulator", 10, kWhite);
        // Where it is now, on a scale like the one of TIME
        const Rect m = inset(modulatorScale(r), 12, 0);
        for (int i = 0; i <= 8; ++i)
            c.fill({m.x + (m.w - 1) * i / 8 - 1, b.y, 2, i == 4 ? 8 : 4}, kGroove);
        if (shape != kModOff)
            tip(c, F(m.x + (v.modulator + 50) * (m.w - 1) / 100) + 0.5f, F(b.y), 0.0f, -1.0f, 11.0f, 7.0f, kRed);
        break;
    }
    default:
        for (int i = 0; i < 4; ++i)
        {
            // A switch for each of four, and for the others how much.
            const Rect k = routeButton(r, i), s = routeSlider(r, i);
            c.fill(k, kKey);
            say(c, k.x + kMargin, k.y + 17, kSwitchNames[i], 10, kInk);
            const float cx = F(k.x + kMargin) + 10.0f, cy = F(k.y + k.h) - 18.0f;
            c.disc(cx, cy, 10.0f, kInk);
            c.disc(cx, cy, 8.0f, v.v[kSwitches[i]] > 0.5 ? kRed : kKey);
            c.fill(s, kKey);
            say(c, s.x + kMargin, s.y + 17, kAmountNames[i], 10, kInk);
            const int x0 = s.x + kMargin, wide = s.w - 2 * kMargin, mid = x0 + wide / 2, y = s.y + s.h - 18;
            const int to = mid + static_cast<int>(v.v[kAmounts[i]] * (wide / 2));
            c.fill({x0, y - 1, wide, 2}, kInk);
            c.fill({mid - 1, y - 6, 2, 12}, kInk);
            c.fill({std::min(mid, to), y - 3, std::abs(to - mid), 6}, kRed);
            c.disc(F(to), F(y), 6.0f, kRed);
        }
        say(c, left, line, "modulator to", 10, kWhite);
        break;
    }
}

// The two keys to play with are round and stand over the dials; the ones that set something are square.
void CirrusScreen::drawFreeze(Canvas& c, const Look& v)
{
    const Rect b = buttonRect(row_, kFreezeButton);
    const bool on = v.v[pFreeze] > 0.5;
    const float x = F(b.x + kSignAt), y = F(b.y) + 0.5f * F(b.h);
    c.disc(x, y, 17.5f, kInk);
    c.disc(x, y, 15.5f, on ? kBlue : kKey);
    crystal(c, x, y, on ? kWhite : kInk);
    say(c, b.x + kWordAt, b.y + b.h / 2 + 5, "freeze", 13, kInk);
}

void CirrusScreen::drawSeed(Canvas& c, const Look& v)
{
    const Rect b = buttonRect(row_, kSeedButton);
    const float x = F(b.x + kSignAt), y = F(b.y) + 0.5f * F(b.h);
    c.disc(x, y, 17.5f, kInk);
    c.disc(x, y, 15.5f, v.seed ? kRed : kKey);
    c.disc(x, y, 5.5f, v.seed ? kWhite : v.blink ? kRed : kInk); // one grain
    say(c, b.x + kWordAt, b.y + b.h / 2 + 5, "seed", 13, kInk);
}

void CirrusScreen::drawButtons(Canvas& c, const Look& v)
{
    const Rect r = row_;
    for (int i = 0; i < kTriggerSources; ++i)
        key(c, buttonRect(r, kTriggerButton + i), Small(choiceText(pTrigger, i)), choice(v.v[pTrigger]) == i, 13);
    const Ink armed = v.arm == kClear ? kRed : kBlue;
    const Rect a = buttonRect(r, kArmButton);
    c.fill(a, v.arm != kNothing ? armed : kKey);
    say(c, a.x + kMargin, a.y + a.h / 2 + 5, v.arm == kClear ? "clear" : "store", 13, v.arm != kNothing ? kWhite : kInk);
    for (int i = 0; i < Cirrus::kSlots; ++i)
    {
        // A memory is a small picture of the sky it was recorded in.
        const Rect b = buttonRect(r, kSlotButton + i);
        const Packed& s = plugin_.slot(i);
        const char t[2] = {static_cast<char>('1' + i), 0};
        const bool filled = ! s.empty(), rim = v.arm == kStore || (v.arm == kClear && filled);
        if (! filled)
        {
            outline(c, b, rim ? armed : kGroove);
            say(c, b.x + kMargin, b.y + 18, t, 11, rim ? armed : kSoft);
            continue;
        }
        c.fill(b, rim ? armed : kNight.bands[4]);
        const Rect w = rim ? inset(b, 3, 3) : b;
        c.fill(w, kNight.bands[4]);
        constexpr int kDomes = 4;
        Skyline line(w.w, F(w.h));
        for (int k = 0; k < kDomes; ++k)
        {
            int loud = 0;
            for (int q = k * static_cast<int>(sizeof s.picture) / kDomes; q < (k + 1) * static_cast<int>(sizeof s.picture) / kDomes; ++q)
                loud = std::max<int>(loud, s.picture[q]);
            const float round = 0.62f * F(w.w) / F(kDomes), h = 3.0f + F(loud) * F(w.h - 21) / 255.0f;
            line.dome(F(w.w) * (F(k) + 0.5f) / F(kDomes), F(w.h) - h + round, round);
        }
        c.banks(w, {{&line, kDay.clouds.far}});
        say(c, b.x + kMargin, b.y + 18, t, 11, kWhite);
        sign(c, s.mode, F(b.x + b.w) - 14.0f, F(b.y) + 12.5f, kWhite, 0.62f);
    }
}

namespace
{
// A dial has the colour of what it moves: the sun, the point of the right window, or the sound.
Ink dialInk(int page, int p)
{
    switch (p)
    {
    case pTime:
    case pSize: return kYellow;
    case pReverb:
    case pFreeze:
    case pWave: return kBlue;
    case pDensity:
    case pShape: return page == kPagePlay ? kRed : kInk;
    case pTimeRnd:
    case pPitchRnd:
    case pToTime:
    case pToSize:
    case pToPitch:
    case pToShape:
    case pToDensity:
    case pToFeedback:
    case pToMix:
    case pToReverb: return kRed;
    default: return kInk;
    }
}
} // namespace

void CirrusScreen::drawDial(Canvas& c, int i, const Look& v)
{
    const Rect r = rect_[kFirstKnob + i];
    const int p = plugin_.indexOf(kPageTable[page_].params[i]);
    if (p < 0)
        return;
    const ParamInfo& d = kParamTable[p];
    const double x = v.v[p], at = (x - d.min) / (d.max - d.min);
    const float cx = F(r.x + kSignAt), cy = F(r.y) + 0.5f * F(r.h);
    constexpr float kSweep = 0.375f; // turns to either side of the top
    const bool list = (d.flags & CLAP_PARAM_IS_ENUM) != 0;
    const int n = list ? static_cast<int>(d.max) + 1 : 0;
    const Ink ink = dialInk(page_, p);

    // A disc, and the slice of it that the value fills. A list has a slice for each choice, and what is off is empty.
    c.disc(cx, cy, 21.0f, kInk);
    c.disc(cx, cy, 19.0f, kKey);
    const bool canBeOff = list && ! std::strcmp(choiceText(static_cast<uint32_t>(p), 0), "Off");
    if (canBeOff && x < 0.5)
        ;
    else if (n == 2 && canBeOff)
        c.disc(cx, cy, 16.0f, ink);
    else if (n == 2)
        c.sector(cx, cy, 16.0f, x > 0.5 ? 0.0f : 0.5f, x > 0.5 ? 0.5f : 1.0f, ink);
    else if (list)
    {
        const float to = (F(2 * choice(x) + 1) / F(n) - 1.0f) * kSweep, half = std::max(kSweep / F(n), 0.042f);
        c.sector(cx, cy, 19.5f, to - half, to + half, ink);
    }
    else
    {
        const double zero = d.min < 0.0 ? -d.min / (d.max - d.min) : 0.0;
        c.sector(cx, cy, 16.0f, F(2.0 * std::min(at, zero) - 1.0) * kSweep, F(2.0 * std::max(at, zero) - 1.0) * kSweep, ink);
        const float a = F(2.0 * at - 1.0) * kSweep * 6.2831853f;
        c.stroke(cx, cy, cx + 18.0f * std::sin(a), cy - 18.0f * std::cos(a), kInk, 3.0f);
    }

    // Three lines: the name, the value, and what it is here.
    const int words = r.x + kWordAt, first = r.y + 13, second = r.y + 32, third = r.y + 47;
    char name[32], more[40];
    std::snprintf(name, sizeof name, "%s", d.name);
    std::snprintf(more, sizeof more, "%s", role(choice(v.v[pMode]), p));
    if (! std::strncmp(d.name, "Mod>", 4))
    {
        std::snprintf(name, sizeof name, "%s", d.name + 4);
        std::snprintf(more, sizeof more, "by mod");
    }
    else if (! std::strncmp(d.name, "Mod ", 4))
    {
        std::snprintf(name, sizeof name, "%s", d.name + 4);
        std::snprintf(more, sizeof more, "modulator");
    }
    else if (char* rnd = std::strstr(name, " Rnd"))
    {
        *rnd = 0;
        std::snprintf(more, sizeof more, "random");
    }
    if (p == pSize)
        if (const Span span = spanOf(v.v, (v.flags & 1) != 0); span.seconds > 0.0)
        {
            char s[24];
            seconds(s, sizeof s, span.seconds);
            std::snprintf(more, sizeof more, span.reverse ? "%s back" : "%s", s);
        }
    say(c, words, first, Small(name), 10, kSoft, kWordsWide);
    char t[32];
    d.toText(x, t, sizeof t);
    if (list)
        say(c, words, second, p == pCharacter ? kCharacterCaps[choice(x)] : static_cast<const char*>(Small(t)), 13, kInk, kWordsWide);
    else
    {
        // The number, and its unit smaller on the same line
        char* unit = std::strrchr(t, ' ');
        if (unit)
            *unit++ = 0;
        const int end = say(c, words, second, t, 14, kInk, kWordsWide - 16);
        if (unit)
            say(c, end + 4, second, unit, 10, kSoft);
    }
    say(c, words, third, more, 10, kSoft, kWordsWide);
}

void CirrusScreen::drawTabs(Canvas& c)
{
    const Rect r = rect_[kTabs];
    c.fill({r.x, r.y, r.w, 2}, kInk);
    for (int i = 0; i < kPages; ++i)
    {
        const Rect t = pageTab(r, i);
        if (i == page_)
            c.fill(t, kInk);
        say(c, t.x + kMargin, t.y + t.h / 2 + 6, kTabNames[i], 13, i == page_ ? kWhite : kInk);
    }
}

// ---- The finger -------------------------------------------------------------------------------------------------

CirrusScreen::Target CirrusScreen::hitSide(int x, int y) const
{
    const Rect r = rect_[kSide];
    using T = Target;
    switch (page_)
    {
    case kPagePlay: return {T::kPad, pDensity, pShape, 0, padHandle(r)};
    case kPageRandom: return {T::kPad, pTimeRnd, pPitchRnd, 0, padHandle(r)};
    case kPageSpace:
        for (int i = 0; i < kCharacters; ++i)
            if (characterButton(r, i).contains(x, y))
                return {T::kChoose, pCharacter, -1, i, {}};
        break;
    case kPageSeed:
        for (int i = 0; i < 15; ++i)
            if (divisionButton(r, i).contains(x, y))
                return i < 13 ? T{T::kChoose, pClock, -1, i, {}} : T{T::kChoose, pOverlap, -1, i - 13, {}};
        break;
    case kPageInput:
        for (int i = 0; i < kSources; ++i)
            if (sourceButton(r, i).contains(x, y))
                return {T::kChoose, pSource, -1, i, {}};
        if (listenButton(r).contains(x, y))
            return {T::kLearn, -1, -1, 0, {}};
        if (waveArea(r).contains(x, y))
            return {T::kBankStep, pBank, -1, x < waveArea(r).x + waveArea(r).w / 2 ? -1 : 1, {}};
        break;
    case kPageMod:
        for (int i = 0; i < kModShapes; ++i)
            if (shapeButton(r, i).contains(x, y))
                return {T::kChoose, pModShape, -1, i, {}};
        break;
    default:
        for (int i = 0; i < 4; ++i)
        {
            if (routeButton(r, i).contains(x, y))
                return {T::kStep, static_cast<int>(kSwitches[i]), -1, 0, {}};
            const Rect s = routeSlider(r, i);
            if (s.contains(x, y))
                return {T::kSlide, static_cast<int>(kAmounts[i]), -1, 0, inset(s, 8, 0)};
        }
        break;
    }
    return {};
}

CirrusScreen::Target CirrusScreen::hit(int x, int y) const
{
    using T = Target;
    if (rect_[kModesPanel].contains(x, y))
    {
        for (int i = 0; i < kModes; ++i)
            if (modeTab(rect_[kModesPanel], i).contains(x, y))
                return {T::kChoose, pMode, -1, i, {}};
    }
    else if (rect_[kSky].contains(x, y))
    {
        // The beam is low for a finger, so the last of the sky belongs to it as well, but for the place where the sun is.
        const Rect in = sunArea(rect_[kSky]), beam = rect_[kScale];
        const int sunX = in.x + static_cast<int>(shown_.v[pTime] * (in.w - 1)), sunY = in.y + static_cast<int>((1.0 - shown_.v[pSize]) * (in.h - 1));
        if (y >= beam.y - beam.h / 2 && std::max(std::abs(x - sunX), std::abs(y - sunY)) > beam.h)
            return {T::kSlide, pTime, -1, 0, in};
        return {T::kPad, pTime, pSize, 0, in};
    }
    else if (rect_[kScale].contains(x, y))
        return {T::kSlide, pTime, -1, 0, sunArea(rect_[kSky])};
    else if (rect_[kSide].contains(x, y))
        return hitSide(x, y);
    else if (row_.contains(x, y))
    {
        for (int i = 0; i < kAllButtons; ++i)
            if (buttonRect(row_, i).contains(x, y))
            {
                if (i == kFreezeButton)
                    return {T::kStep, pFreeze, -1, 0, {}};
                if (i == kSeedButton)
                    return {T::kSeed, -1, -1, 0, {}};
                if (i < kArmButton)
                    return {T::kChoose, pTrigger, -1, i - kTriggerButton, {}};
                if (i == kArmButton)
                    return {T::kArm, -1, -1, 0, {}};
                return {T::kSlot, -1, -1, i - kSlotButton, {}};
            }
    }
    else if (rect_[kTabs].contains(x, y))
    {
        for (int i = 0; i < kPages; ++i)
            if (pageTab(rect_[kTabs], i).contains(x, y))
                return {T::kTab, -1, -1, i, {}};
    }
    else
        for (int i = 0; i < kSix; ++i)
            if (rect_[kFirstKnob + i].contains(x, y))
            {
                const int p = plugin_.indexOf(kPageTable[page_].params[i]);
                return p < 0 ? T{} : T{T::kKnob, p, -1, 0, rect_[kFirstKnob + i]};
            }
    return {};
}

void CirrusScreen::act(const Target& t)
{
    using G = PluginBase::Gesture;
    using T = Target;
    switch (t.kind)
    {
    case T::kChoose:
        if (choice(plugin_.value(static_cast<uint32_t>(t.param))) != t.value)
            plugin_.editFromScreen(static_cast<uint32_t>(t.param), t.value, G::Single);
        break;
    case T::kStep:
        plugin_.editFromScreen(static_cast<uint32_t>(t.param), plugin_.value(static_cast<uint32_t>(t.param)) > 0.5 ? 0.0 : 1.0, G::Single);
        break;
    case T::kBankStep: plugin_.editFromScreen(pBank, (choice(plugin_.value(pBank)) + t.value + kBanks) % kBanks, G::Single); break;
    case T::kKnob:
    {
        // A tap goes to the next choice.
        const ParamInfo& d = kParamTable[t.param];
        if (d.flags & CLAP_PARAM_IS_ENUM)
        {
            const int n = static_cast<int>(d.max) + 1;
            plugin_.editFromScreen(static_cast<uint32_t>(t.param), (choice(plugin_.value(static_cast<uint32_t>(t.param))) + 1) % n, G::Single);
        }
        break;
    }
    case T::kLearn: plugin_.learnGain(); break;
    case T::kArm: arm_ = static_cast<uint8_t>((arm_ + 1) % 3); break;
    case T::kSlot:
        if (arm_ == kClear)
            plugin_.clearSlot(t.value);
        else if (arm_ == kStore || plugin_.slot(t.value).empty())
            plugin_.store(t.value);
        else
            plugin_.recall(t.value);
        arm_ = kNothing;
        ++slotChanges_;
        break;
    case T::kTab:
        page_ = t.value;
        plugin_.suggestPage(static_cast<uint32_t>(page_));
        break;
    default: break;
    }
}

void CirrusScreen::slide(const Target& t, int x, int y, int phase)
{
    using G = PluginBase::Gesture;
    const G g = phase == SIXTEEN_TOUCH_DOWN ? G::Begin : phase == SIXTEEN_TOUCH_UP ? G::End : G::None;
    auto place = [&](int p, double at) {
        const ParamInfo& d = kParamTable[p];
        at = std::clamp(at, 0.0, 1.0);
        if (d.min < 0.0 && std::fabs(at - 0.5) < 0.02)
            at = 0.5; // the middle is easy to find
        plugin_.editFromScreen(static_cast<uint32_t>(p), d.min + at * (d.max - d.min), g);
    };
    if (t.kind == Target::kKnob)
    {
        // The width of the control is half its range; a list moves by one choice every 24 pixels at most.
        const ParamInfo& d = kParamTable[t.param];
        const double range = d.max - d.min;
        const double each = (d.flags & CLAP_PARAM_IS_STEPPED) ? std::min(1.0 / 12.0, range * 0.5 / t.area.w) : range * 0.5 / t.area.w;
        plugin_.editFromScreen(static_cast<uint32_t>(t.param), std::clamp(startValue_ + (x - startX_) * each, d.min, d.max), g);
        return;
    }
    place(t.param, static_cast<double>(x - t.area.x) / std::max(1, t.area.w - 1));
    if (t.kind == Target::kPad)
        place(t.other, 1.0 - static_cast<double>(y - t.area.y) / std::max(1, t.area.h - 1));
}

void CirrusScreen::endDrag()
{
    // Also when the page closes under the finger: no UP comes after that.
    if (dragging_)
    {
        plugin_.endScreenGesture(static_cast<uint32_t>(target_.param));
        if (target_.other >= 0)
            plugin_.endScreenGesture(static_cast<uint32_t>(target_.other));
    }
    if (seeding_)
        plugin_.seedUp();
    dragging_ = seeding_ = down_ = false;
    target_ = {};
}

bool CirrusScreen::touch(int32_t phase, int32_t x, int32_t y)
{
    using T = Target;
    if (phase == SIXTEEN_TOUCH_DOWN)
    {
        endDrag();
        target_ = hit(x, y);
        if (target_.kind == T::kNone)
            return false;
        down_ = true;
        startX_ = x;
        startY_ = y;
        if (target_.param >= 0)
            startValue_ = plugin_.value(static_cast<uint32_t>(target_.param));
        if (target_.kind == T::kSeed)
        {
            seeding_ = true;
            plugin_.seedDown();
        }
        else if (target_.kind == T::kPad || target_.kind == T::kSlide)
        {
            dragging_ = true;
            slide(target_, x, y, phase);
        }
        return true;
    }
    if (! down_)
        return false;
    if (target_.kind == T::kKnob && ! dragging_ && std::abs(x - startX_) > 6)
    {
        dragging_ = true;
        startX_ = x;
        slide(target_, x, y, SIXTEEN_TOUCH_DOWN);
    }
    if (dragging_)
        slide(target_, x, y, phase);
    else if (phase == SIXTEEN_TOUCH_UP && target_.kind != T::kSeed && std::abs(x - startX_) <= kSlop && std::abs(y - startY_) <= kSlop)
        act(target_);
    if (phase == SIXTEEN_TOUCH_UP)
    {
        if (seeding_)
            plugin_.seedUp();
        dragging_ = seeding_ = down_ = false;
        target_ = {};
    }
    return true;
}

bool CirrusScreen::selectorTurn(int32_t delta)
{
    // The big knob moves PITCH by semitones.
    const ParamInfo& d = kParamTable[pPitch];
    const double now = plugin_.value(pPitch), next = std::clamp(now + (delta > 0 ? 1.0 : delta < 0 ? -1.0 : 0.0), d.min, d.max);
    if (next == now)
        return false;
    plugin_.editFromScreen(pPitch, next, PluginBase::Gesture::Single);
    return true;
}

bool CirrusScreen::selectorPush()
{
    act({Target::kStep, pFreeze, -1, 0, {}});
    return true;
}

// ---- The two versions of the extension --------------------------------------------------------------------------

namespace
{
CirrusScreen& screenOf(const void* plugin) { return static_cast<Cirrus*>(PluginBase::from(plugin))->screen(); }

bool preferredSize(const void*, uint16_t* w, uint16_t* h)
{
    *w = SIXTEEN_SCREEN_DEFAULT_WIDTH;
    *h = SIXTEEN_SCREEN_DEFAULT_HEIGHT;
    return true;
}
void open2(const void* p, uint16_t w, uint16_t h) { screenOf(p).open(w, h); }
void close2(const void* p) { screenOf(p).close(); }
uint32_t render2(const void* p, const sixteen_screen_surface_t* s, bool full, sixteen_screen_rect_t* dirty, uint32_t most)
{
    if (! p || ! s || ! s->pixels || (most != 0 && ! dirty))
        return 0;
    Canvas c(s->pixels, s->width, s->height, s->stride);
    return screenOf(p).paint(c, full, dirty, most, s->now_ms);
}
bool touch2(const void* p, int32_t phase, int32_t x, int32_t y) { return screenOf(p).touch(phase, x, y); }
bool turn2(const void* p, int32_t delta) { return screenOf(p).selectorTurn(delta); }
bool push2(const void* p) { return screenOf(p).selectorPush(); }

void open1(const void* p) { screenOf(p).open(SIXTEEN_SCREEN_V1_WIDTH, SIXTEEN_SCREEN_V1_HEIGHT); }
bool render1(const void* p, const sixteen_screen_surface_v1_t* s, bool full)
{
    if (! p || ! s || ! s->pixels)
        return false;
    Canvas c(s->pixels, s->width, s->height, s->stride);
    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
    return screenOf(p).paint(c, full, dirty, SIXTEEN_SCREEN_MAX_DIRTY, s->now_ms) > 0;
}
// The encoders follow the open tab.
bool knobs1(const void* p, uint32_t ids[SIXTEEN_SCREEN_V1_KNOB_COUNT], char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE])
{
    const RemotePage& page = kPageTable[screenOf(p).page()];
    std::copy_n(page.params, SIXTEEN_SCREEN_V1_KNOB_COUNT, ids);
    std::snprintf(tab, SIXTEEN_SCREEN_V1_TAB_NAME_SIZE, "%s", page.name);
    return true;
}
} // namespace

const sixteen_plugin_screen_t CirrusScreen::kVersion2 = {
    sizeof(sixteen_plugin_screen_t), SIXTEEN_SCREEN_VERSION, preferredSize, open2, close2, render2, touch2, turn2, push2};
const sixteen_plugin_screen_v1_t CirrusScreen::kVersion1 = {open1, close2, render1, touch2, turn2, push2, knobs1};

} // namespace cirrus
