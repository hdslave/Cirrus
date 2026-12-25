// SPDX-License-Identifier: MIT
//
// Optional desktop generator of the panel's letters. Normal builds use the checked-in ones.
// c++ -std=c++17 tools/panel_letters.cpp -o build/panel-letters && build/panel-letters > src/panel_letters.inc
//
// The alphabet is drawn here from three things: a ring, a bar and a dot. It has one weight and no capitals, but for the
// two that dB and Hz need. Upright bars lie on whole pixels, so that they stay sharp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979;
constexpr int kLeast = 8, kMost = 18; // heights of an ascender or a digit, in pixels
constexpr char kLast = 'z';

// What a side of a letter looks like to its neighbour.
enum Side
{
    kStraight,
    kRound,
    kOpen
};

using Shape = std::function<bool(double, double)>; // x from the letter's left edge, y up from the baseline

struct Letter
{
    double width = 0.0;
    int below = 0; // rows under the baseline
    Side left = kStraight, right = kStraight;
    std::vector<Shape> parts;
};

struct Size
{
    double h, xh, w, bowl, arch, digit;
    int below;
};

Size sizeOf(int h)
{
    static constexpr int kX[] = {6, 6, 7, 8, 9, 9, 10, 11, 11, 12, 13};
    Size s;
    s.h = h;
    s.xh = kX[h - kLeast];
    s.w = h <= 9 ? 1.6 : h <= 13 ? 2.0 : 2.5;
    s.bowl = s.xh;
    s.arch = s.xh - 1.0;
    s.digit = std::round(h * 0.6);
    s.below = h <= 9 ? 2 : h <= 14 ? 3 : 4;
    return s;
}

Shape box(double x0, double y0, double x1, double y1)
{
    return [=](double x, double y) { return x >= x0 && x < x1 && y >= y0 && y < y1; };
}

// A ring that fills the box, w thick, between two angles in degrees, counted against the clock from three o'clock.
Shape ring(double x0, double y0, double x1, double y1, double w, double from = 0.0, double to = 360.0)
{
    const double cx = 0.5 * (x0 + x1), cy = 0.5 * (y0 + y1), a = 0.5 * (x1 - x0), b = 0.5 * (y1 - y0);
    return [=](double x, double y) {
        const double dx = x - cx, dy = y - cy;
        if (dx * dx / (a * a) + dy * dy / (b * b) > 1.0)
            return false;
        const double ia = a - w, ib = b - w;
        if (ia > 0.0 && ib > 0.0 && dx * dx / (ia * ia) + dy * dy / (ib * ib) < 1.0)
            return false;
        if (to - from >= 360.0)
            return true;
        double t = std::atan2(dy, dx) * 180.0 / kPi;
        while (t < from)
            t += 360.0;
        return t <= to;
    };
}

// A slanted bar from (x0, y0) to (x1, y1), its middle line, cut off flat above and below.
Shape slant(double x0, double y0, double x1, double y1, double w)
{
    const double lo = std::min(y0, y1), hi = std::max(y0, y1), run = (x1 - x0) / (y1 - y0);
    const double half = 0.5 * w * std::sqrt(1.0 + run * run);
    return [=](double x, double y) { return y >= lo && y < hi && std::fabs(x - (x0 + (y - y0) * run)) <= half; };
}

Shape disc(double cx, double cy, double r)
{
    return [=](double x, double y) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r; };
}

Shape clipped(Shape s, Shape by)
{
    return [=](double x, double y) { return s(x, y) && by(x, y); };
}

Letter letter(char ch, int height)
{
    const Size s = sizeOf(height);
    const double h = s.h, x = s.xh, w = s.w, b = s.bowl, n = s.arch, d = s.digit, down = -s.below;
    const double thin = std::max(1.25, w * 0.85); // a bar that lies across
    Letter l;
    auto add = [&](Shape p) { l.parts.push_back(std::move(p)); };
    auto sides = [&](Side a, Side c) {
        l.left = a;
        l.right = c;
    };
    // The bowl of a, b, d, g, p and q; beside a stem it keeps its round side.
    auto bowl = [&] { add(ring(0, 0, b, x, w)); };
    switch (ch)
    {
    case 'a': l.width = b; bowl(); add(box(b - w, 0, b, x)); sides(kRound, kStraight); break;
    case 'b': l.width = b; bowl(); add(box(0, 0, w, h)); sides(kStraight, kRound); break;
    case 'c': l.width = std::ceil(b * 0.86); add(clipped(ring(0, 0, b, x, w), box(0, 0, b * 0.84, x))); sides(kRound, kOpen); add([](double, double) { return false; });
        l.parts[0] = ring(0, 0, b, x, w, 42.0, 318.0); break;
    case 'd': l.width = b; bowl(); add(box(b - w, 0, b, h)); sides(kRound, kStraight); break;
    case 'e': l.width = b; add(ring(0, 0, b, x, w, 0.0, 312.0)); add(box(w * 0.5, 0.5 * x - 0.5 * thin, b - 0.02 * b, 0.5 * x + 0.5 * thin)); sides(kRound, kRound); break;
    case 'f':
    {
        const double stem = 1.0, over = std::round(x * 0.5) + stem;
        l.width = over + 0.0;
        add(box(stem, 0, stem + w, h - 0.5 * x + 0.5));
        add(clipped(ring(stem, h - x + 1.0, stem + x - 1.0, h, w, 90.0, 180.0), box(0, 0, over, h)));
        add(box(0, x - thin, over, x));
        sides(kOpen, kOpen);
        break;
    }
    case 'g':
        l.width = b; l.below = s.below; bowl(); add(box(b - w, down * 0.35, b, x));
        add(ring(0, down, b, down + x, w, 205.0, 360.0));
        sides(kRound, kStraight);
        break;
    case 'h': l.width = n; add(box(0, 0, w, h)); add(box(n - w, 0, n, x - 0.5 * n)); add(ring(0, x - n, n, x, w, 0.0, 180.0)); break;
    case 'i': l.width = w; add(box(0, 0, w, x)); add(disc(0.5 * w, h - 0.62 * w, 0.62 * w)); break;
    case 'j':
        l.width = 1.0 + w; l.below = s.below; add(box(1, down + 1.0, 1 + w, x)); add(box(0, down, 1 + 0.6 * w, down + thin)); add(disc(1 + 0.5 * w, h - 0.62 * w, 0.62 * w));
        sides(kOpen, kStraight);
        break;
    case 'k':
        l.width = std::ceil(x * 0.86); add(box(0, 0, w, h)); add(slant(w * 0.6, 0.42 * x, l.width - 0.62 * w, x, w));
        add(slant(0.46 * l.width, 0.52 * x, l.width - 0.62 * w, 0, w));
        sides(kStraight, kOpen);
        break;
    case 'l': l.width = w; add(box(0, 0, w, h)); break;
    case 'm':
    {
        const double a = std::max(std::round(x * 0.72), 2.0 * w + 1.5); // one arch
        l.width = std::ceil(2.0 * a - w);
        for (double at : {0.0, a - w})
        {
            add(ring(at, x - a, at + a, x, w, 0.0, 180.0));
            add(box(at + a - w, 0, at + a, x - 0.5 * a));
        }
        add(box(0, 0, w, x));
        break;
    }
    case 'n': l.width = n; add(box(0, 0, w, x)); add(box(n - w, 0, n, x - 0.5 * n)); add(ring(0, x - n, n, x, w, 0.0, 180.0)); break;
    case 'o': l.width = b; bowl(); sides(kRound, kRound); break;
    case 'p': l.width = b; l.below = s.below; bowl(); add(box(0, down, w, x)); sides(kStraight, kRound); break;
    case 'q': l.width = b; l.below = s.below; bowl(); add(box(b - w, down, b, x)); sides(kRound, kStraight); break;
    case 'r':
        l.width = std::ceil(n * 0.62); add(box(0, 0, w, x)); add(clipped(ring(0, x - n, n, x, w, 0.0, 180.0), box(0, 0, l.width, x))); sides(kStraight, kOpen);
        break;
    case 's':
    {
        // Two rings of one height that share the middle bar
        const double a = std::round(x * 0.80), t = 0.5 * (x + w);
        l.width = a;
        add(ring(0, x - t, a, x, w, 50.0, 270.0));
        add(ring(0, 0, a, t, w, -130.0, 90.0));
        sides(kRound, kRound);
        break;
    }
    case 't':
    {
        const double arm = height <= 10 ? 1.5 : 2.0;
        l.width = std::ceil(2.0 * arm + w); add(box(arm, 0, arm + w, h - 1.0)); add(box(0, x - thin, l.width, x)); sides(kOpen, kOpen);
        break;
    }
    case 'u': l.width = n; add(box(n - w, 0, n, x)); add(box(0, 0.5 * n, w, x)); add(ring(0, 0, n, n, w, 180.0, 360.0)); break;
    case 'v': l.width = std::ceil(x * 0.92); add(slant(0.55 * w, x, 0.5 * l.width, 0, w)); add(slant(l.width - 0.55 * w, x, 0.5 * l.width, 0, w)); sides(kOpen, kOpen); break;
    case 'w':
    {
        l.width = std::ceil(x * 1.36);
        const double q = l.width * 0.29, m = 0.5 * l.width;
        add(slant(0.55 * w, x, q, 0, w)); add(slant(m, x, q, 0, w)); add(slant(m, x, l.width - q, 0, w)); add(slant(l.width - 0.55 * w, x, l.width - q, 0, w));
        sides(kOpen, kOpen);
        break;
    }
    case 'x': l.width = std::ceil(x * 0.9); add(slant(0.62 * w, 0, l.width - 0.62 * w, x, w)); add(slant(0.62 * w, x, l.width - 0.62 * w, 0, w)); sides(kOpen, kOpen); break;
    case 'y':
    {
        l.width = std::ceil(x * 0.92); l.below = s.below;
        const double m = 0.5 * l.width, run = (l.width - 0.55 * w - m) / x;
        add(slant(0.55 * w, x, m, 0, w)); add(slant(l.width - 0.55 * w, x, m + down * run, down, w));
        sides(kOpen, kOpen);
        break;
    }
    case 'z': l.width = std::ceil(x * 0.82); add(box(0, x - thin, l.width, x)); add(box(0, 0, l.width, thin)); add(slant(0.62 * w, 0, l.width - 0.62 * w, x, w)); sides(kOpen, kOpen); break;
    // Capitals for Hz, dB and 1/4T
    case 'B':
    {
        const double e = 0.5 * (h + thin);
        l.width = std::round(h * 0.62);
        add(box(0, 0, w, h));
        for (double y0 : {0.0, h - e})
        {
            add(ring(l.width - e, y0, l.width, y0 + e, w, -90.0, 90.0));
            add(box(0, y0, l.width - 0.5 * e, y0 + thin));
            add(box(0, y0 + e - thin, l.width - 0.5 * e, y0 + e));
        }
        sides(kStraight, kRound);
        break;
    }
    case 'H': l.width = std::round(h * 0.68); add(box(0, 0, w, h)); add(box(l.width - w, 0, l.width, h)); add(box(0, 0.5 * (h - thin), l.width, 0.5 * (h + thin))); break;
    // Digits are all as wide as each other.
    case '0':
        l.width = d;
        add(clipped(ring(0, h - d, d, h, w), box(0, h - 0.5 * d, d, h)));
        add(clipped(ring(0, 0, d, d, w), box(0, 0, d, 0.5 * d)));
        add(box(0, 0.5 * d, w, h - 0.5 * d)); add(box(d - w, 0.5 * d, d, h - 0.5 * d));
        sides(kRound, kRound);
        break;
    case '1':
    {
        const double at = std::floor(0.5 * d);
        l.width = d; add(box(at, 0, at + w, h)); add(slant(at - 0.18 * d, 0.76 * h, at + 0.5 * w, h - 0.1 * w, w)); sides(kRound, kRound);
        break;
    }
    case '2':
    {
        l.width = d;
        add(ring(0, h - d, d, h, w, -28.0, 172.0));
        const double y = h - 0.5 * d - 0.36 * d;
        add(slant(0.62 * w, thin * 0.5, d - 0.62 * w - 0.03 * d, y + 0.4, w));
        add(box(0, 0, d, thin));
        sides(kRound, kRound);
        break;
    }
    case '3':
    {
        const double e = 0.5 * (h + thin);
        l.width = d;
        add(ring(0, h - e, d, h, w, -90.0, 160.0)); add(ring(0, 0, d, e, w, -160.0, 90.0)); add(box(0.36 * d, 0.5 * (h - thin), 0.55 * d, 0.5 * (h + thin)));
        sides(kRound, kRound);
        break;
    }
    case '4':
    {
        const double up = std::round(0.24 * h), at = d - w - std::round(0.12 * d);
        l.width = d; add(box(at, 0, at + w, h)); add(box(0, up, d, up + thin)); add(slant(0.55 * w, up + 0.5 * thin, at + 0.2 * w, h, w)); sides(kRound, kRound);
        break;
    }
    case '5':
    {
        const double e = std::round(0.64 * h);
        l.width = d; add(box(0.08 * d, h - thin, d - 0.04 * d, h)); add(box(0.08 * d, 0.5 * e, 0.08 * d + w, h)); add(ring(0, 0, d, e, w, -155.0, 128.0)); sides(kRound, kRound);
        break;
    }
    case '6':
    case '9':
    {
        // A ring and a slanted bar that touches it; the 9 is the 6 upside down.
        const double r = 0.5 * d;
        Shape body = ring(0, 0, d, d, w), tail = slant(0.5 * w + 0.02 * d, r + 0.18 * d, d * 0.68, h, w);
        l.width = d;
        if (ch == '9')
        {
            Shape a = body, t = tail;
            body = [=](double px, double py) { return a(d - px, h - py); };
            tail = [=](double px, double py) { return t(d - px, h - py); };
        }
        add(body); add(tail); sides(kRound, kRound);
        break;
    }
    case '7': l.width = d; add(box(0, h - thin, d, h)); add(slant(0.30 * d, 0, d - 0.62 * w, h - 0.5 * thin, w)); sides(kRound, kRound); break;
    case '8':
    {
        const double e = 0.5 * (h + thin), in = 0.04 * d;
        l.width = d; add(ring(in, h - e, d - in, h, w)); add(ring(0, 0, d, e, w)); sides(kRound, kRound);
        break;
    }
    case '.': l.width = std::ceil(1.24 * w); add(disc(0.5 * l.width, 0.62 * w, 0.62 * w)); sides(kRound, kRound); break;
    case ',': l.width = std::ceil(1.24 * w); l.below = 2; add(disc(0.5 * l.width, 0.62 * w, 0.62 * w)); add(slant(0.2 * w, -2, 0.8 * w, 0.6 * w, 0.7 * w)); sides(kRound, kRound); break;
    case ':': l.width = std::ceil(1.24 * w); add(disc(0.5 * l.width, 0.62 * w, 0.62 * w)); add(disc(0.5 * l.width, x - 0.62 * w, 0.62 * w)); sides(kRound, kRound); break;
    case '-': l.width = std::round(0.5 * h); add(box(0, 0.5 * (h - thin), l.width, 0.5 * (h + thin))); sides(kRound, kRound); break;
    case '+':
    {
        l.width = std::round(0.5 * h);
        const double m = 0.5 * l.width;
        add(box(0, 0.5 * (h - thin), l.width, 0.5 * (h + thin))); add(box(m - 0.5 * thin, 0.5 * h - m, m + 0.5 * thin, 0.5 * h + m)); sides(kRound, kRound);
        break;
    }
    case '/': l.width = std::ceil(0.5 * h); add(slant(0.55 * w, 0, l.width - 0.55 * w, h, w * 0.9)); sides(kOpen, kOpen); break;
    case '%':
    {
        const double e = std::round(0.46 * h), t = std::max(1.2, w * 0.7);
        l.width = std::round(0.92 * h);
        add(ring(0, h - e, e, h, t)); add(ring(l.width - e, 0, l.width, e, t)); add(slant(0.24 * l.width, 0, 0.76 * l.width, h, t)); sides(kRound, kRound);
        break;
    }
    case ' ': l.width = std::ceil(0.3 * h); sides(kOpen, kOpen); break;
    default: break;
    }
    return l;
}
} // namespace

int main()
{
    std::puts("// Generated by tools/panel_letters.cpp.");
    std::puts("// Where a letter's coverage begins, its size, its rows above the baseline, and what its sides look like: 0 straight, 1 round, 2 open.");
    std::puts("struct Glyph { unsigned short offset; unsigned char width, rows, left, right; };");
    std::printf("constexpr int kLeast = %d, kMost = %d;\n", kLeast, kMost);
    std::printf("constexpr Glyph lettering[%d][%d] = {\n", kMost - kLeast + 1, kLast - ' ' + 1);
    std::vector<unsigned char> ink;
    int count = 0;
    for (int h = kLeast; h <= kMost; ++h)
    {
        std::puts("    {");
        for (int ch = ' '; ch <= kLast; ++ch)
        {
            const Letter l = letter(static_cast<char>(ch), h);
            const int w = static_cast<int>(std::ceil(l.width - 1.0e-6)), rows = l.parts.empty() ? 0 : h + l.below;
            if (count & 1)
                ++count; // each letter begins with a whole byte
            std::printf("        {%d,%d,%d,%d,%d}, // %c\n", count / 2, w, rows, l.left, l.right, ch == '\\' ? '_' : ch);
            for (int y = 0; y < rows; ++y)
                for (int x = 0; x < w; ++x)
                {
                    constexpr int kFine = 12;
                    int sum = 0;
                    for (int j = 0; j < kFine; ++j)
                        for (int i = 0; i < kFine; ++i)
                        {
                            const double px = x + (i + 0.5) / kFine, py = h - (y + (j + 0.5) / kFine);
                            sum += std::any_of(l.parts.begin(), l.parts.end(), [&](const Shape& s) { return s(px, py); });
                        }
                    const auto coverage = static_cast<unsigned char>((sum * 15 + kFine * kFine / 2) / (kFine * kFine));
                    if (count & 1)
                        ink.back() = static_cast<unsigned char>(ink.back() | coverage << 4);
                    else
                        ink.push_back(coverage);
                    ++count;
                }
        }
        std::puts("    },");
    }
    std::puts("};");
    std::printf("constexpr unsigned char coverage[] = {");
    for (size_t i = 0; i < ink.size(); ++i)
        std::printf(i % 28 ? "%u," : "\n    %u,", ink[i]);
    std::puts("\n};");
    return ink.size() > 65535;
}
