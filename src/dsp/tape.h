// SPDX-License-Identifier: MIT
//
// The recorded sound: a ring of 16-bit frames, written 32 at a time and read at any speed. Playing back a stretch of it
// under an envelope (`Run`) is the one inner loop that every mode shares.
//
// What is stored are the weights of a cubic spline through the sound, not the sound itself. Reading between two frames
// then costs no more than any other four-point interpolation, but the mirror images it leaves are about 15 dB weaker and
// the treble stays. Everything is stored at half level: the weights rise above the sound where it is bright.
//
// The ring exists four times: at the full rate, and filtered at 1/2, 1/4 and 1/8 of it. A run that goes fast reads one of
// those, so high notes do not alias, and they never touch more memory than low ones.
#pragma once

#include "common.h"

namespace cirrus
{

// What the sound goes through on its way in, after the four quality settings of the second module.
enum Character
{
    kClean,    // 16 bits
    kCold,     // 12 bits, soft clipping in the feedback
    kTape,     // 12 bits, the same and darker: warmer with more feedback
    kWornTape, // 8-bit companding, strong saturation, wow and flutter
    kCharacters
};

// 8-bit mu-law: the codes -127 .. 127 and the words they stand for.
struct MuLaw
{
    static int code(int word)
    {
        const int v = std::min(((word < 0 ? -word : word) >> 2) + 33, 8191);
        int segment = 0;
        while ((v >> (segment + 6)) != 0)
            ++segment;
        const int c = segment << 4 | (v >> (segment + 1) & 15);
        return word < 0 ? -c : c;
    }
    static int16_t value(int code)
    {
        const int c = code < 0 ? -code : code;
        const int magnitude = (((((c & 15) << 1) + 33) << (c >> 4)) - 33) << 2;
        return static_cast<int16_t>(code < 0 ? -magnitude : magnitude);
    }
};

struct Tape
{
    static constexpr int kGuard = 4;  // frames after the end that repeat the start, so four can be read from any place
    static constexpr int kRates = 4;  // the full rate and three slower ones
    static constexpr int kLag = 4;    // the frame at place n holds the sound that came in kLag frames before it
    static constexpr float kFull = 16384.0f; // the word for 1.0
    // From these speeds on (65536 is the recorded pitch) the next slower ring is read.
    static constexpr int32_t kFast = 98304, kFaster = 185364, kFastest = 370728; // 1.5, 2.83 and 5.66

    int16_t* data = nullptr; // the full rate, then the slower ones
    int words = 0;     // samples in the full ring, without the guard; a multiple of 4 * kBlock
    bool stereo = true;
    int head = 0;      // the next frame to write; always a multiple of kBlock
    int recorded = 0;  // frames that hold sound, counted back from the head
    static constexpr int kAlways = 1 << 28;
    int slowed = kAlways; // frames that the slower rings hold as well, counted back from the head

    static size_t wordsNeeded(int words) { return static_cast<size_t>(offsetOf(words, kRates)); }
    // Where the ring of rate 1 / 2^rate starts.
    static int offsetOf(int words, int rate)
    {
        int at = 0;
        for (int i = 0; i < rate; ++i)
            at += (words >> i) + 2 * kGuard;
        return at;
    }
    // How many frames of the full rate later than kLag the slower rings hold the same sound.
    static constexpr int lagOf(int rate) { return rate == 0 ? 0 : (rate == 1 ? 14 : (rate == 2 ? 42 : 98)); }
    const int16_t* ring(int rate) const { return data + offsetOf(words, rate); }
    int channels() const { return stereo ? 2 : 1; }
    int capacity() const { return stereo ? words / 2 : words; }

    void forget() // empties the ring without touching its memory
    {
        head = 0;
        recorded = 0;
        settle();
        zeros_ = 0;
        noise_ = Noise();
    }
    // Nothing came before what is written next.
    void settle();
    static constexpr int kLead = 4 * kBlock;
    // Puts a little silence on an empty tape. A head that reaches the oldest sound comes in a few frames late, so there
    // has to be nothing yet to miss.
    void lead();
    // Appends one block. The gain moves from g0 to g1 over it. With `dither` the sound keeps its shape down to silence,
    // over a soft noise; without it what is weaker than one step becomes silence, so an echo that dies away ends.
    // Without `slower` the slower rings are left alone, for a tape that no run reads fast.
    void write(const float* l, const float* r, Character character, float g0, float g1, bool dither, bool slower = true);
    // The last sound that was written.
    float latest(int side) const { return side_[side].in[kBefore - 1]; }
    // Makes the slower rings of a recording that was put into the full one, from place 0 on.
    void rebuild();
    // The frame `delay` frames behind the head, in 0 .. capacity - 1.
    int behind(int delay) const
    {
        int p = head - delay;
        const int size = capacity();
        while (p < 0)
            p += size;
        while (p >= size)
            p -= size;
        return p;
    }

private:
    static constexpr int kBefore = 24;
    // What the filters still need of the blocks before, then the new block, at each rate.
    struct Side
    {
        alignas(16) float in[kBefore + kBlock] = {};
        alignas(16) float half[kBefore + kBlock / 2] = {};
        alignas(16) float quarter[kBefore + kBlock / 4] = {};
        alignas(16) float eighth[kBefore + kBlock / 8] = {};
    };
    template <int sides> void writeRings(Character character, bool dither, int first, int last);
    Side side_[2];
    int32_t left_[2] = {}; // of the last rounding at the full rate
    bool silent_ = true; // nothing but zeros in side_
    int zeros_ = 0;      // blocks of silence so far
    struct Noise
    {
        alignas(16) uint32_t dice[4] = {0x1234567u, 0x89abcdefu, 0x3c6ef372u, 0xa54ff53au};
        uint32_t thrown[kRates][2] = {};
    };
    Noise noise_;
};

// The speed of a run at `ratio`, such that the slower rings follow it exactly.
inline int32_t stepOf(float ratio)
{
    const auto step = static_cast<int32_t>(ratio * 65536.0f);
    return step >= Tape::kFast || step <= -Tape::kFast ? step & ~7 : step;
}
// The sound of a stretch of stored frames at a whole place: `p` points at the frame before, `apart` words between frames.
inline float soundAt(const int16_t* p, int apart)
{
    return static_cast<float>(p[0] + 4 * p[apart] + p[2 * apart]) * (1.0f / (6.0f * Tape::kFull));
}
// The weights for a line of sound: 9 points, the middle one first.
constexpr float kSplineWeight[5] = {1.72823155f, -0.460614756f, 0.120866101f, -0.0303917591f, 0.00602463973f};

// Plays n frames from the ring and adds them to the output. `position` is the first of the four frames around the place
// that is read, so it is one frame earlier than that place.
struct Run
{
    int position;    // 0 .. capacity - 1
    uint32_t phase;  // the fraction, 0 .. 65535
    int32_t step;    // speed, 65536 is the recorded pitch; may be negative
    const float* envelope;
    float ll, lr, rl, rr; // out l = ll * l + lr * r; out r = rl * l + rr * r. Mono tape: ll and rl only.
    float* outL;
    float* outR;
    int frames;
};
// The envelope and the output must have room for frames rounded up to 4, and the envelope must be 0 after `frames`.
void play(const Tape& tape, const Run& run);
// The same in plain C++, to check the other against.
void playPlain(const Tape& tape, const Run& run);

// Where to start reading to hear what was recorded `delay` frames before the frame that sounds. `k` is that frame's
// place in the block that has just been written (0 when the tape stands still). Reading is allowed from
// k + 2 + kLag frames behind.
inline void placeOf(const Tape& tape, int k, double delay, int& position, uint32_t& fraction)
{
    const int whole = static_cast<int>(delay);
    const double rest = delay - whole;
    // One more than the distance to the frame before, for the first of the four points; the tape is kLag frames late.
    int back = whole + 2 - k - Tape::kLag;
    fraction = 0;
    if (rest > 0.0)
    {
        ++back;
        fraction = std::min(static_cast<uint32_t>((1.0 - rest) * 65536.0), 65535u);
    }
    position = tape.behind(back);
}

// Where a run that starts at `position` stands after n frames.
inline void advance(const Tape& tape, int& position, uint32_t& phase, int32_t step, int n)
{
    const int64_t at = static_cast<int64_t>(phase) + static_cast<int64_t>(step) * n;
    int p = position + static_cast<int>(at >> 16);
    phase = static_cast<uint32_t>(at & 0xffff);
    const int size = tape.capacity();
    while (p >= size)
        p -= size;
    while (p < 0)
        p += size;
    position = p;
}

} // namespace cirrus
