// SPDX-License-Identifier: MIT
//
// The words of the tape in blocks of 256 frames. Each side is told from the few words before it by one of four fixed
// predictors, the right side also from the left one, and what remains is written as Rice codes. Words that were rounded
// to fewer bits are divided first, and companded ones are written as the 8-bit codes they stand for.
//
// The bytes: how (0 .. 15 the words divided by 2^how, 16 companded codes), then the blocks as bits, highest first.
#include "packing.h"

#include <cstring>

namespace cirrus
{

namespace
{
constexpr int kFrames = 256; // in a block
constexpr int kCompanded = Packed::kCompanded;
constexpr int kLongRun = 20; // so many ones in a row mean that the plain number follows
constexpr int kPlainBits = 22;

struct Bits
{
    std::vector<uint8_t>& out;
    uint32_t held = 0;
    int count = 0; // of bits in `held`, less than 8 between calls
    void put(uint32_t v, int n) // up to 24
    {
        held = held << n | v;
        count += n;
        while (count >= 8)
        {
            count -= 8;
            out.push_back(static_cast<uint8_t>(held >> count));
        }
        held &= (1u << count) - 1;
    }
    void end()
    {
        if (count > 0)
            put(0, 8 - count);
    }
};

struct Reader
{
    const uint8_t* p;
    const uint8_t* const end;
    uint32_t held = 0;
    int count = 0;
    int past = 0; // bytes that were asked for after the end
    void fill(int n)
    {
        while (count < n)
        {
            held = held << 8 | (p < end ? *p++ : (++past, 0u));
            count += 8;
        }
    }
    uint32_t get(int n) // up to 24
    {
        fill(n);
        count -= n;
        const uint32_t v = held >> count;
        held &= (1u << count) - 1;
        return v;
    }
};

// The last three words of a side, newest first.
struct Before
{
    int32_t a = 0, b = 0, c = 0;
    void push(int32_t v)
    {
        c = b;
        b = a;
        a = v;
    }
    int32_t expect(int order) const
    {
        switch (order)
        {
        case 0: return 0;
        case 1: return a;
        case 2: return 2 * a - b;
        default: return 3 * (a - b) + c;
        }
    }
};

struct Choice
{
    int order = 0;
    uint32_t sum = 0; // of what remains
};
Choice best(const int32_t* x, int n, const Before& before)
{
    int32_t e0 = before.a, e1 = before.a - before.b, e2 = e1 - (before.b - before.c);
    uint32_t sums[4] = {};
    for (int k = 0; k < n; ++k)
    {
        const int32_t d0 = x[k], d1 = d0 - e0, d2 = d1 - e1, d3 = d2 - e2;
        e0 = d0;
        e1 = d1;
        e2 = d2;
        sums[0] += static_cast<uint32_t>(std::abs(d0));
        sums[1] += static_cast<uint32_t>(std::abs(d1));
        sums[2] += static_cast<uint32_t>(std::abs(d2));
        sums[3] += static_cast<uint32_t>(std::abs(d3));
    }
    Choice c{0, sums[0]};
    for (int i = 1; i < 4; ++i)
        if (sums[i] < c.sum)
            c = {i, sums[i]};
    return c;
}

// Two bits for the predictor and four for the length of the codes; 15 there means that nothing remains.
void side(Bits& bits, const int32_t* x, int n, const Choice& c, Before& before)
{
    int k = 0;
    while (k < 14 && (static_cast<uint32_t>(n) << k) < c.sum)
        ++k;
    bits.put(static_cast<uint32_t>(c.order << 4 | (c.sum == 0 ? 15 : k)), 6);
    for (int i = 0; i < n; ++i)
    {
        const int32_t rest = x[i] - before.expect(c.order);
        before.push(x[i]);
        if (c.sum == 0)
            continue;
        const auto u = static_cast<uint32_t>(rest) << 1 ^ static_cast<uint32_t>(rest >> 31);
        const uint32_t high = u >> k;
        if (high < static_cast<uint32_t>(kLongRun))
        {
            const int ones = static_cast<int>(high);
            if (ones + 1 + k <= 24)
                bits.put(((1u << (ones + 1)) - 2) << k | (u & ((1u << k) - 1)), ones + 1 + k);
            else
            {
                bits.put((1u << (ones + 1)) - 2, ones + 1);
                bits.put(u & ((1u << k) - 1), k);
            }
        }
        else
        {
            bits.put((1u << kLongRun) - 1, kLongRun);
            bits.put(u, kPlainBits);
        }
    }
}

void side(Reader& bits, int32_t* x, int n, Before& before)
{
    const uint32_t head = bits.get(6);
    const int order = static_cast<int>(head >> 4), k = static_cast<int>(head & 15);
    for (int i = 0; i < n; ++i)
    {
        int32_t rest = 0;
        if (k != 15)
        {
            int ones = 0;
            while (ones < kLongRun && bits.get(1))
                ++ones;
            const uint32_t u = ones == kLongRun ? bits.get(kPlainBits) : static_cast<uint32_t>(ones) << k | (k > 0 ? bits.get(k) : 0u);
            rest = static_cast<int32_t>(u >> 1 ^ (0u - (u & 1)));
        }
        // Damaged bytes may lead anywhere: the numbers stay where they cannot overflow.
        x[i] = std::clamp(before.expect(order) + rest, -(1 << 20), 1 << 20);
        before.push(x[i]);
    }
}

void picture(Packed& to, const Recording& r)
{
    constexpr int kColumns = sizeof to.picture;
    if (r.mode == kSpectral || r.frames <= 0)
    {
        for (int i = 0; i < kColumns; ++i) // a spectrum has no shape in time
            to.picture[i] = r.empty() ? 0 : static_cast<uint8_t>(40 + (i * 37 + i * i * 11) % 90);
        return;
    }
    const size_t channels = r.stereo ? 2 : 1, words = r.audio.size();
    for (int i = 0; i < kColumns; ++i)
    {
        const size_t from = words / channels * static_cast<size_t>(i) / kColumns * channels;
        const size_t until = words / channels * static_cast<size_t>(i + 1) / kColumns * channels;
        int peak = 0;
        for (size_t k = from; k < until; k += 1 + (until - from) / 600)
            peak = std::max(peak, std::abs(static_cast<int>(r.audio[k])));
        to.picture[i] = static_cast<uint8_t>(std::min(255.0, std::sqrt(peak / static_cast<double>(Tape::kFull)) * 255.0));
    }
}
} // namespace

Packed pack(const Recording& from)
{
    Packed to;
    to.mode = from.mode;
    to.character = from.character;
    to.length = from.length;
    to.stereo = from.stereo;
    to.waves = from.waves;
    to.sampleRate = from.sampleRate;
    to.frames = from.frames;
    to.textures = from.textures;
    picture(to, from);
    if (from.audio.empty())
        return to;

    unsigned used = 0;
    bool companded = from.character == kWornTape;
    for (const int16_t w : from.audio)
    {
        used |= static_cast<uint16_t>(w);
        companded = companded && MuLaw::value(MuLaw::code(w)) == w;
    }
    int down = 0;
    while (down < 15 && ! (used >> down & 1))
        ++down;
    to.audio.reserve(from.audio.size() * 5 / 4 + 64);
    to.audio.push_back(static_cast<uint8_t>(companded ? kCompanded : down));
    Bits bits{to.audio};
    const int channels = from.stereo ? 2 : 1;
    Before l, r, difference;
    int32_t x[3][kFrames];
    for (int at = 0; at < from.frames; at += kFrames)
    {
        const int n = std::min(kFrames, from.frames - at);
        const int16_t* p = from.audio.data() + static_cast<size_t>(at) * static_cast<size_t>(channels);
        for (int c = 0; c < channels; ++c)
            for (int k = 0; k < n; ++k)
                x[c][k] = companded ? MuLaw::code(p[k * channels + c]) : p[k * channels + c] >> down;
        side(bits, x[0], n, best(x[0], n, l), l);
        if (channels == 1)
            continue;
        for (int k = 0; k < n; ++k)
            x[2][k] = x[1][k] - x[0][k];
        const Choice alone = best(x[1], n, r), from1 = best(x[2], n, difference);
        const bool apart = alone.sum <= from1.sum;
        bits.put(apart ? 0 : 1, 1);
        side(bits, x[apart ? 1 : 2], n, apart ? alone : from1, apart ? r : difference);
        for (int k = std::max(n - 3, 0); k < n; ++k)
            (apart ? difference : r).push(x[apart ? 2 : 1][k]);
    }
    bits.end();
    to.audio.shrink_to_fit();
    return to;
}

bool unpack(const Packed& from, Recording& to)
{
    to = Recording();
    const int channels = from.stereo ? 2 : 1;
    if (from.empty() || from.frames < 0 || (from.audio.empty() != (from.frames == 0)))
        return false;
    if (from.frames > 0)
    {
        const int how = from.audio[0];
        if (how > kCompanded)
            return false;
        to.audio.resize(static_cast<size_t>(from.frames) * static_cast<size_t>(channels));
        Reader bits{from.audio.data() + 1, from.audio.data() + from.audio.size()};
        Before l, r, difference;
        int32_t x[3][kFrames];
        for (int at = 0; at < from.frames && bits.past < 4; at += kFrames)
        {
            const int n = std::min(kFrames, from.frames - at);
            side(bits, x[0], n, l);
            if (channels == 2)
            {
                const bool apart = bits.get(1) == 0;
                side(bits, x[apart ? 1 : 2], n, apart ? r : difference);
                for (int k = 0; k < n; ++k)
                    (apart ? x[2][k] : x[1][k]) = apart ? x[1][k] - x[0][k] : x[2][k] + x[0][k];
                for (int k = std::max(n - 3, 0); k < n; ++k)
                    (apart ? difference : r).push(x[apart ? 2 : 1][k]);
            }
            int16_t* p = to.audio.data() + static_cast<size_t>(at) * static_cast<size_t>(channels);
            for (int c = 0; c < channels; ++c)
                for (int k = 0; k < n; ++k)
                {
                    const int32_t v = x[c][k];
                    // Clamp before scaling so even a damaged word cannot overflow at shifts up to 15.
                    p[k * channels + c] = how == kCompanded ? MuLaw::value(std::clamp(v, -127, 127))
                                                            : static_cast<int16_t>(std::clamp(v, -(32768 >> how), 32767 >> how) * (1 << how));
                }
        }
        if (bits.past > 0)
        {
            to = Recording();
            return false;
        }
    }
    to.mode = from.mode;
    to.character = from.character;
    to.length = from.length;
    to.stereo = from.stereo;
    to.waves = from.waves;
    to.sampleRate = from.sampleRate;
    to.frames = from.frames;
    to.textures = from.textures;
    return true;
}

} // namespace cirrus
