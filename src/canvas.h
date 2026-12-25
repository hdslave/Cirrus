// SPDX-License-Identifier: MIT
//
// Drawing into the host's canvas: 32-bit 0xAARRGGBB pixels, rows `stride` pixels apart (SPEC 9, The plug-in's
// screen). Every call is clipped, first to the canvas and then to the clip rectangle, so a panel drawn with its own
// rectangle as the clip never touches a pixel outside it. That is what makes the dirty rectangles of version 2 honest.
#pragma once

#include <cstdint>
#include <initializer_list>

namespace cirrus
{

struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    bool empty() const { return w <= 0 || h <= 0; }
    Rect intersect(const Rect& o) const;
    Rect unite(const Rect& o) const;
};

// The upper edge of a bank of clouds, column by column: the highest of all its domes.
struct Skyline
{
    static constexpr int kMost = 1280; // columns; a wider picture stays without clouds on its right
    Skyline(int width, float ground);
    void dome(float cx, float cy, float radius);
    void raise(int x, float y) { top[x] = y < top[x] ? y : top[x]; } // one column's edge

    int columns;
    float top[kMost + 1];
};

class Canvas
{
  public:
    Canvas(uint32_t* pixels, int width, int height, int stride);
    int width() const { return w_; }
    bool sees(const Rect& r) const { return ! r.intersect(clip_).empty(); }
    int height() const { return h_; }
    void setClip(const Rect& r) { clip_ = r.intersect({0, 0, w_, h_}); }
    const Rect& clip() const { return clip_; }

    void fill(const Rect& r, uint32_t argb);
    void stroke(float x0, float y0, float x1, float y1, uint32_t argb, float weight);
    // Shapes with soft edges, at any place between the pixels.
    void disc(float cx, float cy, float radius, uint32_t argb);
    void arc(float cx, float cy, float radius, float from, float to, uint32_t argb, float weight); // turns, 0 = up
    void sector(float cx, float cy, float radius, float from, float to, uint32_t argb);            // a slice of a disc
    void convex(const float (*corners)[2], int n, uint32_t argb);
    // The upper half of a disc, on the ground at `base`.
    void dome(float cx, float base, float radius, uint32_t argb);
    // Up to three banks of clouds that stand on the ground of `r`, from the back to the front. Their tops are relative to r.
    // A bank may have a lit rim: what stands out of it of a second outline behind it.
    struct Bank
    {
        const Skyline* line;
        uint32_t ink;
        const Skyline* rim = nullptr;
        uint32_t light = 0;
    };
    static constexpr int kMostBanks = 3;
    void banks(const Rect& r, std::initializer_list<Bank> banks);
    // A bar with round ends.
    void pill(float x0, float x1, float cy, float radius, uint32_t argb);
    // A band along n points that are `step` apart: `y` is its middle there and `half` half its weight, and it ends in a point
    // where that comes to nothing.
    void ribbon(float x0, float step, const float* y, const float* half, int n, uint32_t argb);
    // The height of an ascender in pixels, 8 to 18. Letters hang below by up to a quarter of it.
    static int textWidth(const char* s, int height);
    void text(int x, int y, const char* s, int height, uint32_t argb);
    // The same, turned to read upwards: x is the top of the letters, y the lower end of the line.
    void textUp(int x, int y, const char* s, int height, uint32_t argb);

  private:
    // One row of a shape. Its sides run from l0 and r0 at the top of the row to l1 and r1 at the bottom.
    void row(int y, float l0, float l1, float r0, float r1, uint32_t argb, int strength);
    void blend(int x, int y, uint32_t argb, unsigned strength);
    template <bool up> void letters(int x, int y, const char* s, int height, uint32_t argb);

    uint32_t* px_;
    int w_, h_, stride_;
    Rect clip_;
};

} // namespace cirrus
