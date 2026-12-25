// SPDX-License-Identifier: MIT
#include "weather.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace cirrus
{

double scatter(unsigned n)
{
    n = (n ^ 61u) ^ (n >> 4);
    n *= 0x27d4eb2du;
    n ^= n >> 15;
    return (n & 0xffff) / 65536.0;
}

namespace
{
constexpr float kTurn = 6.2831853f;

float some(int n, unsigned salt) { return static_cast<float>(scatter(static_cast<unsigned>(n) * 13u + salt)); }
float smooth(float t) { return t >= 1.0f ? 1.0f : t <= 0.0f ? 0.0f : t * t * (3.0f - 2.0f * t); }
int wrap(int i, int n)
{
    i %= n;
    return i < 0 ? i + n : i;
}
float turns(double t) { return static_cast<float>(t - std::floor(t)); }

// One puff in the outline of a bank and, on the side away from the light, its body.
struct Light
{
    float x, reach, side, down;
    void puff(Skyline& edge, Skyline& body, float cx, float cy, float r) const
    {
        edge.dome(cx, cy, r);
        body.dome(cx + side * std::clamp((cx - x) * reach, -1.0f, 1.0f), cy + down, r);
    }
};
} // namespace

void Weather::open(const Field& field)
{
    field_ = field;
    unit_ = static_cast<float>(std::max(field.h, 1)) / 108.0f; // a tiny picture has no sky at all
    bin_ = static_cast<float>(std::max(field.w, 1)) / static_cast<float>(kBins - 2);
    fresh_ = true;
    for (auto& lane : gust_)
        std::fill(std::begin(lane), std::end(lane), 0.0f);
    for (int i = 0; i < kBins; ++i)
        clear_[i] = clear(static_cast<float>(i) * bin_);
}

void Weather::advance(const Engine::View& view, const Aim& aim, uint32_t now)
{
    if (now != 0 && ! fresh_ && now == clock_)
        return; // the same moment again, for a picture of everything
    const bool snap = now == 0 || fresh_;
    const float dt = snap ? 0.0f : static_cast<float>(std::min(now - clock_, 250u)) * 0.001f;
    clock_ = now;
    fresh_ = false;
    aim_ = aim;
    bool changed = false, moving = false;
    auto part = [&](float seconds) { return snap ? 1.0f : 1.0f - std::exp(-dt / seconds); };
    auto glide = [&](float& x, float to, float step, float least) {
        const float d = to - x;
        if (d == 0.0f)
            return;
        x = snap || std::fabs(d) < least ? to : x + d * step;
        changed = true;
        moving = moving || x != to;
    };

    const float quick = part(0.045f);
    glide(sunX_, aim.time, quick, 0.0008f);
    glide(sunY_, 1.0f - aim.size, quick, 0.004f);
    glide(night_, aim.frozen ? 1.0f : 0.0f, part(0.09f), 0.02f);

    // The clouds go at the tape's speed, and are drawn gently to where the engine says that it is.
    const uint16_t head = view.head.load(std::memory_order_relaxed);
    const float filled = static_cast<float>(view.recorded.load(std::memory_order_relaxed)) / 65535.0f;
    const bool runs = head != head_;
    head_ = head;
    const double was = drift_, target = head / 65535.0;
    double ahead = target - drift_;
    ahead -= std::floor(ahead + 0.5);
    const double real = drift_ + ahead, step = runs ? static_cast<double>(dt / aim.tape) : 0.0, off = ahead - step;
    if (snap || std::fabs(off) * aim.tape > 0.25)
        drift_ = real;
    else if (runs || ahead > 0.0005)
        drift_ += std::max(step + off * static_cast<double>(part(0.12f)), 0.0);
    begin_ = filled > 0.999f ? drift_ - 2.0 : real - static_cast<double>(filled);
    changed = changed || drift_ != was;

    const float rise = part(0.10f);
    float loudest = 0.0f;
    for (int i = 0; i < kColumns; ++i)
    {
        glide(loud_[i], std::sqrt(static_cast<float>(view.loudness[i].load(std::memory_order_relaxed)) * (1.0f / 255.0f)), rise, 0.004f);
        loudest = std::max(loudest, loud_[i]);
    }
    // The same from further off: a mean over some columns, twice.
    float once[kColumns];
    for (int pass = 0; pass < 2; ++pass)
    {
        const float* from = pass ? once : loud_;
        float* to = pass ? soft_ : once;
        float sum = 0.0f;
        for (int k = -kSoftest; k < kSoftest; ++k)
            sum += from[wrap(k, kColumns)];
        for (int i = 0; i < kColumns; ++i)
        {
            sum += from[(i + kSoftest) & (kColumns - 1)];
            to[i] = std::max(sum, 0.0f) * (1.0f / (2 * kSoftest + 1)); // the running sum may end a hair below nothing
            sum -= from[(i - kSoftest) & (kColumns - 1)];
        }
    }

    if (aim.mode == kSpectral)
    {
        const float up = part(0.03f), down = part(0.17f);
        for (int i = 0; i < kColumns; ++i)
        {
            const float to = static_cast<float>(view.spectrum[i].load(std::memory_order_relaxed)) * (1.0f / 255.0f);
            glide(bands_[i], to, to > bands_[i] ? up : down, 0.004f);
        }
    }

    const bool blows = blow(view, dt, snap);
    moving_ = now != 0 && (moving || blows || (runs && loudest > 0.01f));
    if (changed || blows)
        ++serial_;
}

// Each grain, echo or loop feeds the wind where it reads the tape. The wind carries that on to the right, and it fades.
bool Weather::blow(const Engine::View& view, float dt, bool snap)
{
    const bool silent = aim_.waves || aim_.mode == kSpectral, flock = aim_.mode == kSwarm, drawn = aim_.mode == kStretch;
    const float clouds = aim_.frozen ? 0.0f : static_cast<float>(std::max(field_.sun.w, 0)) / aim_.tape / unit_; // a tiny picture has no room for it
    const float fade = snap ? 0.0f : std::exp(-dt / (drawn ? 1.0f : flock ? 0.42f : 0.80f));
    const float rise = snap ? 1.0f : 1.0f - std::exp(-dt / (drawn ? 0.16f : 0.07f));
    float before[kLanes][kBins];
    if (snap)
        std::memcpy(before, gust_, sizeof gust_);
    bool any = false;
    for (int lane = 0; lane < kLanes; ++lane)
    {
        const float speed = (0.5f * clouds + 62.0f + 14.0f * static_cast<float>(lane)) * unit_, shift = speed * dt / bin_;
        float* g = gust_[lane];
        const int whole = static_cast<int>(shift);
        const float rest = shift - static_cast<float>(whole);
        int b = kBins - 1;
        float here = b >= whole ? g[b - whole] : 0.0f;
        for (; b >= 0; --b)
        {
            const float left = b > whole ? g[b - whole - 1] : 0.0f;
            const float v = (here + (left - here) * rest) * fade;
            const bool blows = v >= 0.004f;
            g[b] = blows ? v : 0.0f;
            any = any || blows;
            here = left;
        }
    }
    if (! silent)
        for (int i = 0; i < Engine::kPlaces; ++i)
        {
            const int level = view.level[i].load(std::memory_order_relaxed);
            if (level < 4)
                continue;
            // As strong as what it reads there: silence makes no wind.
            const float age = static_cast<float>(view.place[i].load(std::memory_order_relaxed)) * (1.0f / 65535.0f);
            const float heard = at(loud_, drift_ - static_cast<double>(std::max(age, 0.03f))); // what is newer has yet to rise
            const float strength = std::sqrt(static_cast<float>(level) * (1.0f / 255.0f)) * std::min(1.0f, 2.8f * heard);
            if (strength < 0.05f)
                continue;
            const float x = static_cast<float>(field_.sun.x) + age * static_cast<float>(field_.sun.w - 1);
            // As long as the piece that it plays, within reason
            const float half = (flock ? 15.0f : drawn ? 95.0f : std::clamp(0.5f * aim_.piece * static_cast<float>(field_.sun.w) / unit_, 30.0f, 90.0f)) * unit_;
            auto feed = [&](int lane, float middle, float reach, float most) {
                const int from = std::max(0, static_cast<int>((middle - reach) / bin_)), to = std::min(kBins - 1, static_cast<int>((middle + reach) / bin_) + 1);
                for (int b = from; b <= to; ++b)
                {
                    const float want = most * smooth(1.0f - std::fabs(static_cast<float>(b) * bin_ - middle) / reach);
                    float& g = gust_[lane][b];
                    if (want > g)
                    {
                        g += (want - g) * rise;
                        any = any || g > 0.0f;
                    }
                }
            };
            if (flock)
                feed(i % kLanes, x + (some(i, 1) - 0.5f) * 30.0f * unit_, half, strength);
            else
            {
                // A stream of three, the longest in the middle
                const int lane = 1 + (i * 3) % (kLanes - 2);
                feed(lane, x, half, strength);
                feed(lane - 1, x - 0.5f * half, 0.62f * half, 0.75f * strength);
                feed(lane + 1, x + 0.35f * half, 0.5f * half, 0.85f * strength);
            }
        }
    if (snap)
        return std::memcmp(before, gust_, sizeof gust_) != 0;
    if (any)
        breeze_ += static_cast<double>(dt);
    return any;
}

// Nothing passes behind the name at the left edge.
float Weather::clear(float x) const { return smooth((x - 18.0f * unit_) / (46.0f * unit_)); }

// What one of the pictures of the tape shows at a place on it
float Weather::at(const float (&columns)[kColumns], double tape) const
{
    const float x = turns(tape) * static_cast<float>(kColumns);
    const int i = static_cast<int>(x);
    const float a = columns[i & (kColumns - 1)], b = columns[(i + 1) & (kColumns - 1)];
    return a + (b - a) * (x - static_cast<float>(i));
}

// The clouds that keep no exact place: how much sound there is about x pixels from the left
float Weather::about(float x) const
{
    const double tape = drift_ - static_cast<double>(std::clamp((x - static_cast<float>(field_.sun.x)) / static_cast<float>(field_.sun.w - 1), 0.0f, 1.0f));
    return at(soft_, tape) * smooth(static_cast<float>(tape - begin_) * 14.0f);
}

// High up, in three groups: long thin feathers with a lifted end. More REVERB draws them out.
void Weather::drawFeathers(Canvas& c, const Rect& r, uint32_t ink) const
{
    if (aim_.reverb < 0.02f)
        return;
    static constexpr float kGroup[3][4] = {{0.10f, 0.10f, 0.34f, 2.0f}, {0.50f, 0.08f, 0.52f, 2.6f}, {0.86f, 0.14f, 0.40f, 1.8f}}; // place, height, length, weight
    constexpr int kNodes = 25;
    for (int k = 0; k < 3; ++k)
        for (int strand = 0; strand < 3; ++strand)
        {
            const float n = static_cast<float>(strand), length = kGroup[k][2] * (0.25f + 0.75f * aim_.reverb) * static_cast<float>(r.w) * (1.0f - 0.24f * n);
            const float lap = static_cast<float>(r.w) * 1.5f;
            const float at = turns(static_cast<double>(kGroup[k][0]) + breeze_ * (0.006 + 0.002 * k) + static_cast<double>(drift_ * 0.05)) * lap - 0.25f * static_cast<float>(r.w);
            const float from = at - 0.5f * length + 6.0f * n * unit_;
            float y[kNodes], half[kNodes];
            for (int i = 0; i < kNodes; ++i)
            {
                const float u = static_cast<float>(i) / (kNodes - 1), away = 1.0f - u;
                y[i] = static_cast<float>(r.y) + kGroup[k][1] * static_cast<float>(r.h) + unit_ * (4.5f * n + 2.0f * u - 5.0f * away * away * away);
                half[i] = unit_ * kGroup[k][3] * (1.0f - 0.25f * n) * std::min(1.0f, 4.0f * u) * away * std::min(1.0f, 0.35f + 1.3f * aim_.reverb) * clear(from + u * length);
            }
            c.ribbon(static_cast<float>(r.x) + from, length / (kNodes - 1), y, half, kNodes, ink);
        }
}

void Weather::drawFar(Canvas& c, const Rect& r, const Inks& inks) const
{
    // Further off, the same sound: softer, bluer and slower.
    const float ground = static_cast<float>(r.h), space = 19.0f * unit_;
    Skyline far(r.w, ground);
    const double at = drift_ * 0.42 * static_cast<double>(static_cast<float>(field_.sun.w) / space);
    const int first = static_cast<int>(std::floor(at));
    const float begin = static_cast<float>(at - std::floor(at)) * space - 2.0f * space;
    bool any = false;
    for (int k = 0; begin + static_cast<float>(k) * space < static_cast<float>(r.w) + 2.0f * space; ++k)
    {
        const int id = first - k;
        const float x = begin + static_cast<float>(k) * space, loud = about(x);
        const float h = std::sqrt(loud) * (0.44f + 0.26f * some(id, 7)) * ground;
        if (h < 1.5f)
            continue;
        const float round = std::min(h, (13.0f + 9.0f * some(id, 3)) * unit_);
        far.dome(x, ground - h + round, round);
        any = true;
    }
    if (any)
        c.banks(r, {{&far, inks.far}});
}

void Weather::drawNear(Canvas& c, const Rect& r, const Inks& inks) const
{
    const float ground = static_cast<float>(r.h), high = 0.74f * ground, left = static_cast<float>(field_.sun.x), wide = static_cast<float>(field_.sun.w - 1);
    const Light light = {left + sunX_ * wide, 4.0f / static_cast<float>(r.w), 2.2f * unit_, 1.9f * unit_};
    Skyline edge(r.w, ground), bank(r.w, ground), foldEdge(r.w, ground), fold(r.w, ground), frontEdge(r.w, ground), front(r.w, ground);

    // The recording itself: each puff belongs to its place on the tape, and comes with it.
    const int newest = static_cast<int>(std::floor(drift_ * kPuffs));
    bool any = false;
    int heap = 0;
    float low = 0.0f, more = 0.0f; // how high the heap begins, and what it gains to the next one
    for (int k = 0; k <= kPuffs; ++k)
    {
        const int id = newest - k, own = wrap(id, kPuffs) * 2;
        const double place = static_cast<double>(id) / kPuffs;
        const float age = static_cast<float>(drift_ - place);
        // They rise from the ground at the new end and sink into it at the old one.
        const float there = smooth(age * 24.0f) * smooth((1.0f - age) * 20.0f) * smooth(static_cast<float>(place - begin_) * 16.0f + 1.0f);
        if (there <= 0.0f)
            continue;
        auto near = [&](int d) { return loud_[(own + d) & (kColumns - 1)]; };
        const float loud = 0.28f * near(0) + 0.21f * (near(-1) + near(1)) + 0.11f * (near(-2) + near(2)) + 0.04f * (near(-3) + near(3));
        // Some stand higher than others, in heaps of nine or so.
        const int step = wrap(id, 9);
        if (const int own9 = (id - step) / 9; own9 != heap || ! any)
        {
            heap = own9;
            low = some(heap, 11);
            more = some(heap + 1, 11) - low;
        }
        const float swell = low + more * smooth(static_cast<float>(step) / 9.0f);
        const float h = loud * high * there * (0.62f + 0.50f * swell);
        if (h < 1.0f)
            continue;
        any = true;
        const float x = left + age * wide + (some(id, 5) - 0.5f) * 6.0f * unit_;
        const float tall = h * (id % 3 ? 0.76f + 0.16f * some(id, 2) : 1.0f);
        const float round = std::clamp(h * (0.20f + 0.17f * some(id, 9)), std::min(h, 4.0f * unit_), 16.0f * unit_);
        light.puff(edge, bank, x, ground - tall + round, round);
        // A second row of heads in its lap
        const float lap = h * (0.40f + 0.24f * some(id, 17)), small = std::clamp(h * (0.15f + 0.15f * some(id, 19)), std::min(lap, 3.5f * unit_), 13.0f * unit_);
        light.puff(foldEdge, fold, x + 4.0f * unit_, ground - lap + small, small);
    }

    // In front, low and nearer: they pass faster.
    const float space = 15.0f * unit_;
    const double at = drift_ * 1.38 * static_cast<double>(static_cast<float>(field_.sun.w) / space);
    const int first = static_cast<int>(std::floor(at));
    const float begin = static_cast<float>(at - std::floor(at)) * space - 2.0f * space;
    for (int k = 0; begin + static_cast<float>(k) * space < static_cast<float>(r.w) + 2.0f * space; ++k)
    {
        const int id = first - k;
        const float x = begin + static_cast<float>(k) * space, h = about(x) * (0.17f + 0.20f * some(id, 23)) * ground;
        if (h < 1.0f)
            continue;
        any = true;
        const float round = std::min(h, (9.0f + 6.0f * some(id, 29)) * unit_);
        light.puff(frontEdge, front, x, ground - h + round, round);
    }
    if (any)
        c.banks(r, {{&bank, inks.bank, &edge, inks.edge}, {&fold, inks.fold, &foldEdge, inks.edge}, {&front, inks.front, &frontEdge, inks.edge}});
}

void Weather::drawWind(Canvas& c, const Rect& r, uint32_t ink, bool near) const
{
    const bool flock = aim_.mode == kSwarm, drawn = aim_.mode == kStretch;
    // It blows about as high as the sun stands.
    const float middle = static_cast<float>(field_.sun.y) + sunY_ * static_cast<float>(field_.sun.h - 1);
    const float centre = static_cast<float>(r.y) + 0.42f * middle + 0.25f * static_cast<float>(r.h);
    const float swing = (flock ? 6.0f : drawn ? 3.0f : 5.0f) * unit_, wave = (flock ? 150.0f : drawn ? 420.0f : 270.0f) * unit_;
    const float beat = (flock ? 74.0f : drawn ? 330.0f : 175.0f) * unit_, apart = (flock ? 9.0f : 7.5f) * unit_;
    const float ad = kTurn * bin_ / wave, bd = ad / 0.43f, dd = kTurn * bin_ / beat;
    const float asd = std::sin(ad), acd = std::cos(ad), bsd = std::sin(bd), bcd = std::cos(bd), dsd = std::sin(dd), dcd = std::cos(dd);
    float y[kBins], half[kBins];
    for (int lane = near ? kLanes - kNearLanes : 0; lane < (near ? kLanes : kLanes - kNearLanes); ++lane)
    {
        const float* g = gust_[lane];
        int first = 0, last = kBins; // where it blows, and one bin to either side
        while (first < kBins && g[first] == 0.0f)
            ++first;
        if (first == kBins)
            continue;
        while (g[last - 1] == 0.0f)
            --last;
        first = std::max(first - 1, 0);
        last = std::min(last + 1, kBins);
        const float n = static_cast<float>(lane), weight = (1.55f + 0.24f * n) * unit_;
        const double pace = static_cast<double>(unit_) * (48.0 + 9.0 * lane);
        // Two waves that travel with the wind, and a slower swelling: sines by turning a step for each bin.
        auto start = [&](float length, double speed, float offset) { return kTurn * (offset - turns(breeze_ * speed / static_cast<double>(length))); };
        const float a = start(wave, pace, 0.13f * n), b = start(0.43f * wave, pace * 1.5, 0.31f * n), d = start(beat, pace * 1.9, some(lane, 31));
        float as = std::sin(a), ac = std::cos(a), bs = std::sin(b), bc = std::cos(b), ds = std::sin(d), dc = std::cos(d);
        auto turn = [](float& s, float& co, float sd, float cd) {
            const float t = s * cd + co * sd;
            co = co * cd - s * sd;
            s = t;
        };
        const float base = centre + (n - 0.5f * (kLanes - 1)) * apart;
        for (int i = 0; i < last; ++i)
        {
            if (i >= first)
            {
                y[i] = base + swing * (as + 0.25f * bs);
                half[i] = g[i] * (2.0f - g[i]) * weight * (0.70f + 0.30f * ds) * clear_[i];
            }
            turn(as, ac, asd, acd);
            turn(bs, bc, bsd, bcd);
            turn(ds, dc, dsd, dcd);
        }
        std::fill(half, half + first, 0.0f);
        c.ribbon(static_cast<float>(r.x), bin_, y, half, last, ink);
    }
}

} // namespace cirrus
