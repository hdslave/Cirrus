// SPDX-License-Identifier: MIT
//
// The recorded sound: a ring of 16-bit frames, written 32 at a time and read at any speed. Playing back a stretch of it
// under an envelope (`Run`) is the one inner loop that every mode shares.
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

// 8-bit mu-law: the 255 levels that kWornTape has.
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
    static constexpr int kFull = 32767; // what a full-scale sound is on the tape
    static constexpr int kGuard = 4; // frames after the end that repeat the start, so four can be read from any place

    int16_t* data = nullptr;
    int words = 0;     // samples in the ring, without the guard; a multiple of 2 * kBlock
    bool stereo = true;
    int head = 0;      // the next frame to write; always a multiple of kBlock
    int recorded = 0;  // frames that hold sound, counted back from the head

    static size_t wordsNeeded(int words) { return static_cast<size_t>(words) + 2 * kGuard; }
    int channels() const { return stereo ? 2 : 1; }
    int capacity() const { return stereo ? words / 2 : words; }

    void forget() // empties the ring without touching its memory
    {
        head = 0;
        recorded = 0;
    }
    // Appends one block. The gain moves from g0 to g1 over it.
    void write(const float* l, const float* r, Character character, float g0, float g1);
    // The overview for the screen: the loudest sample of the block, 0..255.
    static uint8_t loudness(const float* l, const float* r);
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
};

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
// k + 2 frames behind.
inline void placeOf(const Tape& tape, int k, double delay, int& position, uint32_t& fraction)
{
    const int whole = static_cast<int>(delay);
    const double rest = delay - whole;
    int back = whole + 2 - k; // one more than the distance to the frame before, for the first of the four points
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
