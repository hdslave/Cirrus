// SPDX-License-Identifier: MIT
#include "canvas.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace cirrus
{

namespace
{
// The SP-16's processor has no instruction for these, and the library's are slow.
inline int floorOf(float v)
{
    const int i = static_cast<int>(v);
    return i - (static_cast<float>(i) > v);
}
inline int ceilOf(float v) { return -floorOf(-v); }
} // namespace

Rect Rect::intersect(const Rect& o) const
{
    const int x0 = std::max(x, o.x), y0 = std::max(y, o.y);
    const int x1 = std::min(x + w, o.x + o.w), y1 = std::min(y + h, o.y + o.h);
    return x1 > x0 && y1 > y0 ? Rect{x0, y0, x1 - x0, y1 - y0} : Rect{};
}

Rect Rect::unite(const Rect& o) const
{
    if (empty())
        return o;
    if (o.empty())
        return *this;
    const int x0 = std::min(x, o.x), y0 = std::min(y, o.y);
    const int x1 = std::max(x + w, o.x + o.w), y1 = std::max(y + h, o.y + o.h);
    return {x0, y0, x1 - x0, y1 - y0};
}

Canvas::Canvas(uint32_t* pixels, int width, int height, int stride)
    : px_(pixels), w_(width), h_(height), stride_(stride), clip_{0, 0, width, height}
{
}

void Canvas::fill(const Rect& r, uint32_t c)
{
    const Rect a = r.intersect(clip_);
#if defined(__ARM_NEON) && !defined(__aarch64__)
    if (a.empty())
        return;
    // The screen API guarantees pixel alignment, but pitch may include padding.
    const auto colour = vdupq_n_u32(c);
    for (int y = a.y; y < a.y + a.h; ++y)
    {
        uint32_t* out = px_ + y * stride_ + a.x;
        int left = a.w;
        for (; left >= 16; left -= 16, out += 16)
        {
            vst1q_u32(out, colour);
            vst1q_u32(out + 4, colour);
            vst1q_u32(out + 8, colour);
            vst1q_u32(out + 12, colour);
        }
        for (; left >= 4; left -= 4, out += 4)
            vst1q_u32(out, colour);
        if (left & 2)
        {
            out[0] = out[1] = c;
            out += 2;
        }
        if (left & 1)
            *out = c;
    }
#else
    for (int y = a.y; y < a.y + a.h; ++y)
        std::fill_n(px_ + y * stride_ + a.x, a.w, c);
#endif
}

static inline uint32_t over(uint32_t pixel, uint32_t ink, unsigned a)
{
    auto channel = [&](unsigned mask) { return (((ink & mask) * a + (pixel & mask) * (256 - a)) >> 8) & mask; };
    return 0xff000000 | channel(0xff00ff) | channel(0xff00);
}

void Canvas::blend(int x, int y, uint32_t ink, unsigned a)
{
    auto& pixel = px_[y * stride_ + x];
    pixel = over(pixel, ink, a);
}

void Canvas::row(int y, float l0, float l1, float r0, float r1, uint32_t ink, int strength)
{
    if (y < clip_.y || y >= clip_.y + clip_.h)
        return;
    const float lo = std::min(l0, l1), li = std::max(l0, l1), ri = std::min(r0, r1), ro = std::max(r0, r1);
    const int first = std::max(clip_.x, floorOf(lo));
    const int last = std::min(clip_.x + clip_.w, ceilOf(ro)); // one behind
    // Pixels that both sides leave whole
    int a = std::clamp(ceilOf(li), first, std::max(first, last));
    int b = std::clamp(floorOf(ri), a, std::max(a, last));
    const float ls = 1.0f / std::max(li - lo, 1.0f), rs = 1.0f / std::max(ro - ri, 1.0f);
    const float lm = 0.5f * (lo + li), rm = 0.5f * (ri + ro);
    auto edge = [&](int from, int to) {
        for (int x = from; x < to; ++x)
        {
            const float at = static_cast<float>(x) + 0.5f;
            const float cover = std::min(std::clamp((at - lm) * ls + 0.5f, 0.0f, 1.0f), std::clamp((rm - at) * rs + 0.5f, 0.0f, 1.0f));
            if (const auto t = static_cast<unsigned>(cover * static_cast<float>(strength)))
                blend(x, y, ink, t);
        }
    };
    edge(first, a);
    if (strength >= 256)
        fill({a, y, b - a, 1}, ink);
    else
        for (int x = a; x < b; ++x)
            blend(x, y, ink, static_cast<unsigned>(strength));
    edge(b, last);
}

void Canvas::disc(float cx, float cy, float r, uint32_t ink)
{
    const int from = std::max(clip_.y, floorOf(cy - r));
    const int to = std::min(clip_.y + clip_.h, ceilOf(cy + r));
    auto half = [&](float y) { return std::sqrt(std::max(r * r - (y - cy) * (y - cy), 0.0f)); };
    float h0 = half(static_cast<float>(from));
    for (int y = from; y < to; ++y)
    {
        const float top = static_cast<float>(y), h1 = half(top + 1.0f);
        // The first and the last row are only partly inside.
        const float inside = std::min(top + 1.0f, cy + r) - std::max(top, cy - r);
        row(y, cx - h0, cx - h1, cx + h0, cx + h1, ink, inside >= 1.0f ? 256 : static_cast<int>(inside * 256.0f));
        h0 = h1;
    }
}

void Canvas::pill(float x0, float x1, float cy, float r, uint32_t ink)
{
    const int from = std::max(clip_.y, floorOf(cy - r));
    const int to = std::min(clip_.y + clip_.h, ceilOf(cy + r));
    auto half = [&](float y) { return std::sqrt(std::max(r * r - (y - cy) * (y - cy), 0.0f)); };
    float h0 = half(static_cast<float>(from));
    for (int y = from; y < to; ++y)
    {
        const float top = static_cast<float>(y), h1 = half(top + 1.0f);
        const float inside = std::min(top + 1.0f, cy + r) - std::max(top, cy - r);
        row(y, x0 + r - h0, x0 + r - h1, x1 - r + h0, x1 - r + h1, ink, inside >= 1.0f ? 256 : static_cast<int>(inside * 256.0f));
        h0 = h1;
    }
}

void Canvas::dome(float cx, float base, float r, uint32_t ink)
{
    const Rect before = clip_;
    clip_ = clip_.intersect({clip_.x, clip_.y, clip_.w, static_cast<int>(base) - clip_.y});
    disc(cx, base, r, ink);
    clip_ = before;
}

void Canvas::convex(const float (*p)[2], int n, uint32_t ink)
{
    float top = p[0][1], bottom = p[0][1];
    for (int i = 1; i < n; ++i)
    {
        top = std::min(top, p[i][1]);
        bottom = std::max(bottom, p[i][1]);
    }
    auto sides = [&](float y, float& l, float& r) {
        y = std::clamp(y, top, bottom);
        l = 1.0e9f;
        r = -1.0e9f;
        for (int i = 0; i < n; ++i)
        {
            const float *a = p[i], *b = p[(i + 1) % n];
            if (y < std::min(a[1], b[1]) || y > std::max(a[1], b[1]))
                continue;
            const float run = b[1] - a[1];
            for (float x : {run == 0.0f ? a[0] : a[0] + (b[0] - a[0]) * (y - a[1]) / run, run == 0.0f ? b[0] : a[0] + (b[0] - a[0]) * (y - a[1]) / run})
            {
                l = std::min(l, x);
                r = std::max(r, x);
            }
        }
    };
    float l0, r0;
    sides(static_cast<float>(floorOf(top)), l0, r0);
    for (int y = floorOf(top); y < ceilOf(bottom); ++y)
    {
        const float at = static_cast<float>(y), inside = std::min(at + 1.0f, bottom) - std::max(at, top);
        float l1, r1;
        sides(at + 1.0f, l1, r1);
        row(y, l0, l1, r0, r1, ink, inside >= 1.0f ? 256 : static_cast<int>(inside * 256.0f));
        l0 = l1;
        r0 = r1;
    }
}

void Canvas::sector(float cx, float cy, float r, float from, float to, uint32_t ink)
{
    constexpr float kTurn = 6.2831853f;
    if (to - from <= 0.0f)
        return;
    if (to - from >= 1.0f)
        return disc(cx, cy, r, ink);
    // On the right of the first side and on the left of the last one
    const float ax = std::sin(from * kTurn), ay = -std::cos(from * kTurn), bx = std::sin(to * kTurn), by = -std::cos(to * kTurn);
    const bool wide = to - from > 0.5f;
    const Rect box = Rect{floorOf(cx - r), floorOf(cy - r), ceilOf(2.0f * r) + 2, ceilOf(2.0f * r) + 2}.intersect(clip_);
    for (int y = box.y; y < box.y + box.h; ++y)
        for (int x = box.x; x < box.x + box.w; ++x)
        {
            const float dx = static_cast<float>(x) + 0.5f - cx, dy = static_cast<float>(y) + 0.5f - cy;
            const float a = ax * dy - ay * dx, b = dx * by - dy * bx;
            const float in = std::min(wide ? std::max(a, b) : std::min(a, b), r - std::sqrt(dx * dx + dy * dy)) + 0.5f;
            if (in > 0.0f)
                blend(x, y, ink, static_cast<unsigned>(std::min(in, 1.0f) * 256.0f));
        }
}

void Canvas::arc(float cx, float cy, float r, float from, float to, uint32_t ink, float weight)
{
    const int n = std::max(1, ceilOf(std::fabs(to - from) * 24.0f));
    constexpr float kTurn = 6.2831853f;
    // One rotation, repeated
    const float step = (to - from) * kTurn / static_cast<float>(n), cs = std::cos(step), sn = std::sin(step);
    float x = std::sin(from * kTurn) * r, y = -std::cos(from * kTurn) * r;
    for (int i = 0; i < n; ++i)
    {
        const float nx = x * cs - y * sn, ny = x * sn + y * cs;
        stroke(cx + x, cy + y, cx + nx, cy + ny, ink, weight);
        x = nx;
        y = ny;
    }
}

Skyline::Skyline(int width, float ground) : columns(std::min(width, kMost)) { std::fill_n(top, columns + 1, ground); }

void Skyline::dome(float cx, float cy, float radius)
{
    int x = std::max(0, ceilOf(cx - radius));
    const int last = std::min(columns, floorOf(cx + radius));
    const float square = radius * radius;
#if defined(__ARM_NEON)
    static constexpr float kCount[4] = {0.0f, 1.0f, 2.0f, 3.0f};
    float32x4_t d = vaddq_f32(vdupq_n_f32(static_cast<float>(x) - cx), vld1q_f32(kCount));
    for (; x + 3 <= last; x += 4)
    {
        // The root by an estimate and one step is right to a hundredth of a pixel here.
        const float32x4_t v = vmaxq_f32(vsubq_f32(vdupq_n_f32(square), vmulq_f32(d, d)), vdupq_n_f32(1.0e-3f));
        float32x4_t e = vrsqrteq_f32(v);
        e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(v, e), e));
        vst1q_f32(top + x, vminq_f32(vld1q_f32(top + x), vsubq_f32(vdupq_n_f32(cy), vmulq_f32(v, e))));
        d = vaddq_f32(d, vdupq_n_f32(4.0f));
    }
#endif
    for (; x <= last; ++x)
    {
        const float at = static_cast<float>(x) - cx;
        top[x] = std::min(top[x], cy - std::sqrt(std::max(square - at * at, 0.0f)));
    }
}

namespace
{
// An outline for each column, from its height at the two sides: the row where the edge begins, the first row that is whole, and
// how much of a row it covers, at first and more with each row. All in whole numbers, so that the loops over the pixels stay
// in the integer unit.
struct Outline
{
    alignas(16) int16_t begin[Skyline::kMost + 8], whole[Skyline::kMost + 8];
    alignas(16) uint16_t cover[Skyline::kMost + 8], each[Skyline::kMost + 8]; // 32768 is a whole row
    int highest; // of the whole rows
    Outline() {} // only what is used is set
    void trace(const float* top, int n, int height)
    {
        highest = height;
        int x = 0;
#if defined(__ARM_NEON)
        const float32x4_t one = vdupq_n_f32(1.0f), zero = vdupq_n_f32(0.0f), ground = vdupq_n_f32(static_cast<float>(height));
        int16x4_t least = vdup_n_s16(static_cast<int16_t>(height));
        for (; x + 4 <= n; x += 4)
        {
            const float32x4_t left = vld1q_f32(top + x), right = vld1q_f32(top + x + 1);
            const float32x4_t high = vminq_f32(vmaxq_f32(vminq_f32(left, right), zero), ground), low = vminq_f32(vmaxq_f32(vmaxq_f32(left, right), zero), ground);
            const float32x4_t run = vaddq_f32(vsubq_f32(low, high), one);
            float32x4_t part = vrecpeq_f32(run);
            part = vmulq_f32(part, vrecpsq_f32(run, part));
            part = vmulq_f32(vmulq_f32(part, vrecpsq_f32(run, part)), vdupq_n_f32(32768.0f));
            const int32x4_t first = vcvtq_s32_f32(high);
            const int16x4_t to = vmin_s16(vmovn_s32(vaddq_s32(vcvtq_s32_f32(low), vdupq_n_s32(1))), vdup_n_s16(static_cast<int16_t>(height)));
            vst1_s16(begin + x, vmovn_s32(first));
            vst1_s16(whole + x, to);
            vst1_u16(cover + x, vqmovun_s32(vcvtq_s32_f32(vmulq_f32(vsubq_f32(vaddq_f32(vcvtq_f32_s32(first), one), high), part))));
            vst1_u16(each + x, vqmovun_s32(vcvtq_s32_f32(part)));
            least = vmin_s16(least, to);
        }
        least = vpmin_s16(least, least);
        highest = std::min<int>(highest, vget_lane_s16(vpmin_s16(least, least), 0));
#endif
        for (; x < n; ++x)
        {
            const float ground1 = static_cast<float>(height);
            const float high1 = std::clamp(std::min(top[x], top[x + 1]), 0.0f, ground1), low1 = std::clamp(std::max(top[x], top[x + 1]), 0.0f, ground1);
            const float part1 = 32768.0f / (low1 - high1 + 1.0f);
            const int first1 = static_cast<int>(high1);
            begin[x] = static_cast<int16_t>(first1);
            whole[x] = static_cast<int16_t>(std::min(static_cast<int>(low1) + 1, height));
            cover[x] = static_cast<uint16_t>((static_cast<float>(first1 + 1) - high1) * part1);
            each[x] = static_cast<uint16_t>(part1);
            highest = std::min<int>(highest, whole[x]);
        }
    }
};
} // namespace

void Canvas::banks(const Rect& r, std::initializer_list<Bank> banks)
{
    const Rect a = r.intersect(clip_);
    const int count = static_cast<int>(banks.size());
    if (a.x != r.x || a.y != r.y || a.w != r.w || a.h != r.h || count < 1 || count > kMostBanks) // only whole pictures
        return;
    const Bank* const bank = banks.begin();
    int n = r.w;
    for (int k = 0; k < count; ++k)
        n = std::min({n, bank[k].line->columns, bank[k].rim ? bank[k].rim->columns : n});

    Outline body[kMostBanks], rim[kMostBanks];
    int highest = r.h;
    for (int k = 0; k < count; ++k)
    {
        body[k].trace(bank[k].line->top, n, r.h);
        highest = std::min(highest, body[k].highest);
        if (bank[k].rim)
            rim[k].trace(bank[k].rim->top, n, r.h);
    }

    // The middle of the front bank is whole from its lowest valley down.
    const int from = (n / 8 + 7) & ~7, to = (n - n / 8) & ~7;
    int valley = 0;
    for (int x = from; x < to; ++x)
        valley = std::max<int>(valley, body[count - 1].whole[x]);
    if (to > from)
        fill({r.x + from, r.y + valley, to - from, r.h - valley}, bank[count - 1].ink);

    auto rows = [&](auto layers) {
        constexpr int kLayers = decltype(layers)::value;
        for (int y = highest; y < r.h; ++y)
        {
            uint32_t* out = px_ + (r.y + y) * stride_ + r.x;
            const bool split = to > from && y >= valley;
            for (int part = 0; part < (split ? 2 : 1); ++part)
            {
                int x = part ? to : 0;
                const int end = split && ! part ? from : n;
#if defined(__ARM_NEON)
                const int16x8_t here = vdupq_n_s16(static_cast<int16_t>(y));
                for (; x + 8 <= end; x += 8)
                {
                    uint32x4_t p = vld1q_u32(out + x), q = vld1q_u32(out + x + 4);
                    for (int k = 0; k < kLayers; ++k)
                    {
                        const int16x8_t in = vreinterpretq_s16_u16(vcleq_s16(vld1q_s16(body[k].whole + x), here));
                        const uint32x4_t ink = vdupq_n_u32(bank[k].ink);
                        p = vbslq_u32(vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(in))), ink, p);
                        q = vbslq_u32(vreinterpretq_u32_s32(vmovl_s16(vget_high_s16(in))), ink, q);
                    }
                    vst1q_u32(out + x, p);
                    vst1q_u32(out + x + 4, q);
                }
#endif
                for (; x < end; ++x)
                    for (int k = 0; k < kLayers; ++k)
                        if (body[k].whole[x] <= y)
                            out[x] = bank[k].ink;
            }
        }
    };
    if (count == 1)
        rows(std::integral_constant<int, 1>{});
    else if (count == 2)
        rows(std::integral_constant<int, 2>{});
    else
        rows(std::integral_constant<int, 3>{});

    // The rims and the edges, from the back to the front; what a bank in front hides is left out.
    alignas(16) int16_t open[kMostBanks][Skyline::kMost + 8];
    for (int k = count - 1; k >= 0; --k)
    {
        const int16_t* const behind = body[k].whole;
        if (k == count - 1)
        {
            std::copy_n(behind, n, open[k]);
            continue;
        }
        const int16_t *const next = open[k + 1], *const rimmed = bank[k + 1].rim ? rim[k + 1].whole : next;
        for (int x = 0; x < n; ++x)
            open[k][x] = std::min({behind[x], next[x], rimmed[x]});
    }
    uint32_t* const origin = px_ + r.y * stride_ + r.x;
    for (int k = 0; k < count; ++k)
    {
        const Outline& b = body[k];
        const Outline& e = rim[k];
        const uint32_t ink = bank[k].ink, light = bank[k].light;
        const bool rimmed = bank[k].rim != nullptr;
        for (int x = 0; x < n; ++x)
        {
            const int end = open[k][x];
            int y = b.begin[x];
            if (rimmed && e.begin[x] < end)
            {
                const int solid = std::min<int>(e.whole[x], end), step = e.each[x];
                int at = e.begin[x], part = e.cover[x];
                uint32_t* p = origin + at * stride_ + x;
                for (; at < solid; ++at, p += stride_, part += step)
                    *p = over(*p, light, static_cast<unsigned>(std::min(part >> 7, 256)));
                for (; at < end; ++at, p += stride_)
                    *p = light;
            }
            if (y < end)
            {
                const int step = b.each[x];
                int part = b.cover[x];
                uint32_t* p = origin + y * stride_ + x;
                for (; y < end; ++y, p += stride_, part += step)
                    *p = over(*p, ink, static_cast<unsigned>(std::min(part >> 7, 256)));
            }
        }
    }
}

void Canvas::ribbon(float x0, float step, const float* y, const float* half, int n, uint32_t ink)
{
    if (step <= 0.0f)
        return;
    const float back = 1.0f / step, bottom = static_cast<float>(clip_.y + clip_.h);
    for (int i = 0; i + 1 < n; ++i)
    {
        if (half[i] < 0.06f && half[i + 1] < 0.06f)
            continue;
        const float from = x0 + static_cast<float>(i) * step;
        const int last = std::min(clip_.x + clip_.w, ceilOf(from + step - 0.5f));
        const float dy = (y[i + 1] - y[i]) * back, dh = (half[i + 1] - half[i]) * back;
        for (int x = std::max(clip_.x, ceilOf(from - 0.5f)); x < last; ++x)
        {
            const float at = static_cast<float>(x) + 0.5f - from, mid = y[i] + at * dy, h = half[i] + at * dh;
            const float top = std::max(mid - h, static_cast<float>(clip_.y)), low = std::min(mid + h, bottom);
            // In 256ths of a row: the first and the last are partly covered, the others whole.
            const int t = static_cast<int>(top * 256.0f), l = static_cast<int>(low * 256.0f);
            if (l <= t)
                continue;
            int row = t >> 8;
            const int final = l >> 8;
            if (row == final)
            {
                blend(x, row, ink, static_cast<unsigned>(l - t));
                continue;
            }
            blend(x, row, ink, static_cast<unsigned>(256 - (t & 255)));
            for (++row; row < final; ++row)
                px_[row * stride_ + x] = ink;
            if (l & 255)
                blend(x, row, ink, static_cast<unsigned>(l & 255));
        }
    }
}

// A fractional stroke for the panel lettering and small pictograms. Work
// within the clip and use squared distance for one pixel of edge coverage.
void Canvas::stroke(float x0, float y0, float x1, float y1, uint32_t ink, float weight)
{
    const float outer = 0.5f * (weight + 1), edge = outer * outer;
    const float dx = x1 - x0, dy = y1 - y0;
    const float inv = 1.0f / std::max(0.0001f, dx * dx + dy * dy);
    const int xMin = std::max(clip_.x, int(std::min(x0, x1) - outer));
    const int yMin = std::max(clip_.y, int(std::min(y0, y1) - outer));
    const int xMax = std::min(clip_.x + clip_.w, int(std::max(x0, x1) + outer) + 1);
    const int yMax = std::min(clip_.y + clip_.h, int(std::max(y0, y1) + outer) + 1);
    const float slope = 256 / weight;
#if defined(__ARM_NEON) && !defined(__aarch64__)
    // Project four pixel centres at a time. Preserve the scalar operation
    // order, truncation and packed-channel rounding at the stroke edges.
    const uint32x4_t opaque = vdupq_n_u32(0xff000000);
    const float32x4_t zero = vdupq_n_f32(0.f), one = vdupq_n_f32(1.f);
    const float32x4_t delta = {0.f, 1.f, 2.f, 3.f};
#endif
    for (int y = yMin; y < yMax; ++y)
    {
        int x = xMin;
#if defined(__ARM_NEON) && !defined(__aarch64__)
        const auto py = vdupq_n_f32(y - y0);
        for (; x + 4 <= xMax; x += 4)
        {
            const auto px = vsubq_f32(vaddq_f32(vdupq_n_f32(float(x)), delta), vdupq_n_f32(x0));
            const auto dot = vaddq_f32(vmulq_n_f32(px, dx), vmulq_n_f32(py, dy));
            const auto t = vmaxq_f32(zero, vminq_f32(one, vmulq_n_f32(dot, inv)));
            const auto u = vsubq_f32(px, vmulq_n_f32(t, dx));
            const auto v = vsubq_f32(py, vmulq_n_f32(t, dy));
            const auto remaining = vsubq_f32(vdupq_n_f32(edge), vmulq_f32(u, u));
            const auto coverage = vsubq_f32(remaining, vmulq_f32(v, v));
            const auto mask = vcgtq_f32(coverage, zero);
            const auto a = vminq_u32(vdupq_n_u32(256), vcvtq_u32_f32(vmulq_n_f32(vmaxq_f32(coverage, zero), slope)));
            uint32_t* out = px_ + y * stride_ + x;
            const auto dest = vld1q_u32(out);
            auto channel = [&](uint32_t bits) {
                const auto part = vandq_u32(dest, vdupq_n_u32(bits));
                const auto diff = vsubq_u32(vdupq_n_u32(ink & bits), part);
                const auto sum = vmlaq_u32(vshlq_n_u32(part, 8), diff, a);
                return vandq_u32(vshrq_n_u32(sum, 8), vdupq_n_u32(bits));
            };
            const auto rgb = vorrq_u32(channel(0xff00ff), channel(0xff00));
            vst1q_u32(out, vbslq_u32(mask, vorrq_u32(opaque, rgb), dest));
        }
#endif
        for (; x < xMax; ++x)
        {
            const float t = std::clamp(((x - x0) * dx + (y - y0) * dy) * inv, 0.f, 1.f);
            const float u = (x - x0) - t * dx, v = (y - y0) - t * dy;
            const float coverage = edge - u * u - v * v;
            if (coverage <= 0)
                continue;
            auto& pixel = px_[y * stride_ + x];
            const unsigned a = std::min(256u, unsigned(coverage * slope));
            auto channel = [&](unsigned mask) {
                return (((ink & mask) * a + (pixel & mask) * (256 - a)) >> 8) & mask;
            };
            pixel = 0xff000000 | channel(0xff00ff) | channel(0xff00);
        }
    }
}

namespace
{
#include "panel_letters.inc"

const Glyph& glyph(char ch, int h) { return lettering[h - kLeast][(ch >= ' ' && ch <= 'z' ? ch : ' ') - ' ']; }

// The space between two letters goes by the sides that they turn to each other: bars need the most, open sides the least.
int between(int h, const Glyph& a, const Glyph& b)
{
    static constexpr int8_t kGap[3][3] = {{3, 2, 1}, {2, 1, 1}, {1, 1, 1}};
    const int gap = kGap[a.right][b.left];
    return h <= 11 ? std::max(1, std::min(gap, h - 8)) : h >= 15 && (a.right != 2 || b.left != 2) ? gap + 1 : gap;
}
} // namespace

int Canvas::textWidth(const char* s, int height)
{
    const int h = std::clamp(height, kLeast, kMost);
    int width = 0;
    for (; *s; ++s)
    {
        const Glyph& g = glyph(*s, h);
        width += g.width + (s[1] ? between(h, g, glyph(s[1], h)) : 0);
    }
    return width;
}

template <bool up> void Canvas::letters(int x, int y, const char* s, int height, uint32_t ink)
{
    const int h = std::clamp(height, kLeast, kMost);
    for (; *s; ++s)
    {
        const Glyph& g = glyph(*s, h);
        const Rect box = up ? Rect{x, y - g.width, g.rows, g.width} : Rect{x, y, g.width, g.rows};
        const Rect r = box.intersect(clip_);
        for (int j = r.y; j < r.y + r.h; ++j)
            for (int i = r.x; i < r.x + r.w; ++i)
            {
                const int k = up ? (i - x) * g.width + y - 1 - j : (j - y) * g.width + i - x;
                const unsigned a = (coverage[g.offset + k / 2] >> (4 * (k & 1))) & 15;
                if (a == 15)
                    px_[j * stride_ + i] = ink;
                else if (a)
                    blend(i, j, ink, a * 17);
            }
        const int step = g.width + (s[1] ? between(h, g, glyph(s[1], h)) : 0);
        (up ? y : x) += up ? -step : step;
    }
}

void Canvas::text(int x, int y, const char* s, int height, uint32_t ink) { letters<false>(x, y, s, height, ink); }
void Canvas::textUp(int x, int y, const char* s, int height, uint32_t ink) { letters<true>(x, y, s, height, ink); }

} // namespace cirrus
