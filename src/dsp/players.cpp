// SPDX-License-Identifier: MIT
#include "players.h"

namespace cirrus
{

// ---------------------------------------------------------------- looping delay

void Looper::init(float sampleRate)
{
    fade_ = 64.0f * sampleRate / 32000.0f;
    slew_ = 1.0f - std::exp(-1.6f * kBlock / sampleRate); // the delay time follows the knob in about a second
    reset();
}

void Looper::reset()
{
    now_ = Voice();
    for (Voice& v : tail_)
        v = Voice();
    delay_ = phase_ = duration_ = point_ = 0.0;
    tap_ = sinceTap_ = 0;
    synced_ = frozen_ = false;
    fresh_ = true;
}

void Looper::leave(float fade)
{
    if (now_.level <= 0.0f)
        return;
    // Seeds close to each other or to the seam leave more than one behind.
    Voice* v = tail_;
    for (Voice& other : tail_)
        if (other.level < v->level)
            v = &other;
    *v = now_;
    v->slope = -now_.level / fade;
}

void Looper::playVoice(const Tape& tape, Voice& v, int at, int frames, float* l, float* r)
{
    if (frames <= 0 || (v.level <= 0.0f && v.slope <= 0.0f))
        return;
    alignas(16) float e[kBlock + kPad];
    F4 g = ramp4(v.level + v.slope, v.slope);
    const F4 dg = splat(4.0f * v.slope), zero = splat(0.0f), one = splat(1.0f);
    for (int k = 0; k < frames; k += 4)
    {
        store(e + k, vmax(vmin(g, one), zero));
        g = g + dg;
    }
    for (int k = frames; k < ((frames + 3) & ~3); ++k)
        e[k] = 0.0f;
    const bool stereo = tape.stereo;
    play(tape, {v.position, v.phase, v.step, e, 1.0f, 0.0f, stereo ? 0.0f : 1.0f, 1.0f, l + at, r + at, frames});
    advance(tape, v.position, v.phase, v.step, frames);
    v.level = clamp01(v.level + v.slope * static_cast<float>(frames));
    if (v.level >= 1.0f || v.level <= 0.0f)
        v.slope = 0.0f;
}

void Looper::render(const Tape& tape, bool frozen, bool clocked, float position, float size, float ratio, const uint8_t* seeds,
                    float* l, float* r, Triggers& starts)
{
    starts.count = 0;
    const int longest = std::max(tape.recorded - 2 * kBlock - 16 - static_cast<int>(fade_), 256);
    const int apart = clocked ? 32 * tape.capacity() : tape.capacity(); // no taps for longer than this: not in time any more
    int start = -1;
    for (int k = 0; k < kBlock; ++k)
        if (seeds[k] & kSeedStart)
        {
            tap_ = sinceTap_ + k + 1;
            while (clocked && tap_ >= tape.capacity() - 256)
                tap_ = (tap_ + 1) / 2;
            synced_ = tap_ > 176 && tap_ < tape.capacity() - 256;
            sinceTap_ = -(k + 1);
            if (start < 0)
                start = k;
            starts.add(k, 0.0f, 1.0f);
        }
    sinceTap_ += kBlock;
    if (sinceTap_ > apart)
    {
        tap_ = sinceTap_ = 0;
        synced_ = false;
    }

    if (! frozen)
    {
        const int whole = tape.capacity() - 2 * kBlock - 16;
        const double wanted = synced_ ? std::min(tap_, whole) : static_cast<double>(position) * whole;
        const double least = kBlock + 4 + Tape::kLag;
        const double from = fresh_ ? wanted : delay_;
        const double to = from + (wanted - from) * static_cast<double>(slew_);
        const double a = std::max(from, least), b = std::max(to, least);
        if (frozen_ || fresh_)
        {
            leave(fade_);
            now_.level = 0.0f;
        }
        // Silent until the tape reaches back that far.
        const bool there = std::max(a, b) + kBlock < tape.recorded;
        now_.slope = there ? (now_.level < 1.0f ? 1.0f / fade_ : 0.0f) : (now_.level > 0.0f ? -1.0f / fade_ : 0.0f);
        placeOf(tape, 0, a, now_.position, now_.phase);
        now_.step = static_cast<int32_t>((1.0 - (b - a) * (1.0 / kBlock)) * 65536.0);
        playVoice(tape, now_, 0, kBlock, l, r);
        for (Voice& v : tail_)
            playVoice(tape, v, 0, kBlock, l, r);
        delay_ = to;
        phase_ = 0.0;
        duration_ = 0.0;
        frozen_ = fresh_ = false;
        return;
    }

    // Where the next round of the loop will be.
    // The seam of a round fades out past the round's end, which must not reach the record head: the oldest sound is there.
    const double least = static_cast<double>(fade_) + 4 + Tape::kLag;
    double duration = (0.01 + 0.99 * static_cast<double>(size * size * size)) * longest;
    if (synced_)
        duration = std::min(tap_, longest);
    duration = std::max(duration, 64.0);
    double point = static_cast<double>(position) * longest * (15.0 / 16.0) + least;
    if (point + duration >= longest)
        point = std::max(longest - duration, least);
    const double step = synced_ ? 1.0 : static_cast<double>(ratio);

    int at = 0;
    while (at < kBlock)
    {
        if (phase_ >= duration_ || at == start || ! frozen_)
        {
            const float fade = std::min(fade_, static_cast<float>(0.4 * duration)) / static_cast<float>(std::max(step, 1.0));
            leave(fade);
            const double late = (frozen_ && at != start) ? phase_ - duration_ : 0.0;
            phase_ = std::min(std::max(late, 0.0), step);
            duration_ = duration;
            point_ = point;
            now_.level = 0.0f;
            now_.slope = 1.0f / fade;
            placeOf(tape, 0, duration_ - phase_ + point_, now_.position, now_.phase);
            if (at == start)
                start = -1;
            else
                starts.add(at, 0.0f, 1.0f);
            frozen_ = true;
        }
        now_.step = stepOf(static_cast<float>(step));
        int n = kBlock - at;
        if (start > at)
            n = std::min(n, start - at);
        if (phase_ + step * n >= duration_)
            n = std::min(n, std::max(1, static_cast<int>((duration_ - phase_) / step + 0.999)));
        playVoice(tape, now_, at, n, l, r);
        for (Voice& v : tail_)
            playVoice(tape, v, at, n, l, r);
        phase_ += step * n;
        at += n;
    }
    fresh_ = false;
}

namespace
{
inline float ageOf(const Tape& tape, int position)
{
    int d = tape.head - position;
    if (d < 0)
        d += tape.capacity();
    return static_cast<float>(d) / static_cast<float>(tape.capacity());
}
} // namespace

int Looper::places(const Tape& tape, float* place, float* level) const
{
    place[0] = ageOf(tape, now_.position);
    level[0] = now_.level;
    return 1;
}

int Stretcher::places(const Tape& tape, float* place, float* level) const
{
    for (int i = 0; i < 2; ++i)
    {
        place[i] = ageOf(tape, window_[i].position);
        level[i] = window_[i].at < 1.0f ? window_[i].at : std::max(2.0f - window_[i].at, 0.0f);
    }
    return 2;
}

// ---------------------------------------------------------------- time stretch

void Stretcher::init(float sampleRate)
{
    scale_ = sampleRate / 32000.0f;
    longest_ = 4096.0f * scale_;
    reset();
}

void Stretcher::reset()
{
    window_[0] = window_[1] = window_[2] = Window();
    window_[2].at = 2.0f;
    size_ = static_cast<int>(longest_ * 0.5f) & ~3;
    smooth_ = pitch_ = 0.0f;
    ratio_ = 1.0f;
    rise_ = 1.0f;
    riseStep_ = 0.5f;
    sinceSeed_ = 0;
    stage_ = kIdle;
    source_ = target_ = compared_ = 0;
    bits_ = best_ = 0;
    bestScore_ = 0;
}

int Stretcher::bestMatch() const
{
    return static_cast<int>((static_cast<int64_t>(best_) * stride_) >> 16);
}

// Starts a window at the best place found, and the search for the one after it.
void Stretcher::schedule(const Tape& tape, Window& w, bool frozen, int k)
{
    const int capacity = tape.capacity();
    auto wrap = [capacity](int p) {
        while (p < 0)
            p += capacity;
        while (p >= capacity)
            p -= capacity;
        return p;
    };
    const int first = wrap(target_ + bestMatch());
    w.position = wrap(first - 1);
    w.phase = 0;
    w.step = stepOf(ratio_);
    w.at = 0.0f;
    w.slope = 2.0f * ratio_ / static_cast<float>(size_);
    w.renewed = false;
    const int half = size_ / 2; // of this window: where the next one comes in

    const float error = clampf(pitch_ - smooth_, -12.0f, 12.0f);
    smooth_ += error;
    ratio_ = semitonesToRatio(clampf(smooth_, -48.0f, 48.0f));

    int size = static_cast<int>(semitonesToRatio((sizeKnob_ - 1.0f) * 60.0f) * longest_);
    if (std::abs(size - size_) > 64)
    {
        size = size_ + ((size - size_) / 32);
        size_ = size - (size % 4);
    }
    size_ = std::max(std::min(size_, (tape.recorded / 4) & ~3), 128);

    const float back = 2.0f * static_cast<float>(size_) / ratio_ + 2.0f * static_cast<float>(size_) + static_cast<float>(half);
    const float limit = std::max(static_cast<float>(tape.recorded - 2 * kBlock) - back, 0.0f);
    // The earliest place a window may start; the search looks one window further. The next window has to go on where this
    // one is half over. What is compared begins half a window before both places, because more is not recorded yet.
    const int moving = frozen ? 0 : kBlock - k;
    source_ = first;
    const int behind = moving + kBlock + 4 + static_cast<int>(limit * position_) + 2 * size_;
    target_ = wrap(tape.head - behind);
    compared_ = wrap(target_ - half);

    const float stride = clampf(static_cast<float>(size_) / (2048.0f * scale_), 1.0f, 2.0f) * scale_;
    stride_ = static_cast<int32_t>(stride * std::max(ratio_, 1.25f) * 65536.0f);
    bits_ = std::min(static_cast<int>((static_cast<int64_t>(size_) << 16) / stride_) & ~31, kBits);
    cursor_ = 0;
    best_ = 0;
    bestScore_ = 0;
    if (bits_ < 32 || behind + half > tape.recorded) // nothing to compare, as just after the start
    {
        stage_ = kIdle;
        return;
    }
    stage_ = kLoadSource;
    // Loading a bit costs about as much as comparing four words.
    const int cost = 3 * bits_ + bits_ * (2 + (bits_ >> 7));
    const float frames = 0.5f * static_cast<float>(size_) / (static_cast<float>(w.step) * (1.0f / 65536.0f));
    const int blocks = static_cast<int>(frames * (1.0f / kBlock)) - 1;
    budget_ = blocks < 1 ? 1 << 30 : cost / blocks + 32;
    if (blocks < 1)
        work(tape, budget_);
}

namespace
{
// How many of the bits agree between a and b shifted left by `shift`.
CIRRUS_NOINLINE uint32_t agreement(const uint32_t* a, const uint32_t* b, int words, int shift)
{
#if CIRRUS_NEON
    const int32x4_t left = vdupq_n_s32(shift), right = vdupq_n_s32(shift - 32);
    uint32x4_t sum = vdupq_n_u32(0);
    int i = 0;
    for (; i + 4 <= words; i += 4)
    {
        const uint32x4_t moved = vorrq_u32(vshlq_u32(vld1q_u32(b + i), left), vshlq_u32(vld1q_u32(b + i + 1), right));
        const uint8x16_t same = vcntq_u8(vreinterpretq_u8_u32(vmvnq_u32(veorq_u32(vld1q_u32(a + i), moved))));
        sum = vpadalq_u16(sum, vpaddlq_u8(same));
    }
    const uint32x2_t half = vadd_u32(vget_low_u32(sum), vget_high_u32(sum));
    uint32_t total = vget_lane_u32(vpadd_u32(half, half), 0);
#else
    uint32_t total = 0;
    int i = 0;
#endif
    for (; i < words; ++i)
    {
        const uint32_t moved = shift ? (b[i] << shift) | (b[i + 1] >> (32 - shift)) : b[i];
        uint32_t c = ~(a[i] ^ moved);
        c = c - ((c >> 1) & 0x55555555u);
        c = (c & 0x33333333u) + ((c >> 2) & 0x33333333u);
        total += (((c + (c >> 4)) & 0x0f0f0f0fu) * 0x01010101u) >> 24;
    }
    return total;
}

// The signs of n samples of the tape, `stride` apart, starting `from` strides after `start`. First sample in the top bit.
// They come from the ring at half the rate: the waves have to fit, not the noise on them.
CIRRUS_NOINLINE void signs(const Tape& tape, int start, int32_t stride, int from, int n, uint32_t* out)
{
    const int capacity = tape.capacity() >> 1;
    const int16_t* const data = tape.ring(1);
    stride >>= 1;
    int64_t offset = static_cast<int64_t>(from) * stride;
    int at = ((start + Tape::lagOf(1)) >> 1) + static_cast<int>(offset >> 16);
    while (at >= capacity)
        at -= capacity;
    uint32_t phase = static_cast<uint32_t>(offset & 0xffff);
    const int whole = stride >> 16;
    const uint32_t part = static_cast<uint32_t>(stride & 0xffff);
    uint32_t bits = 0;
    for (int i = 0; i < n; ++i)
    {
        const int s = tape.stereo ? data[2 * at] + data[2 * at + 1] : data[at];
        bits = (bits << 1) | (s > 0 ? 1u : 0u);
        if ((i & 31) == 31)
            out[(from + i) >> 5] = bits;
        phase += part;
        at += whole + static_cast<int>(phase >> 16);
        phase &= 0xffff;
        if (at >= capacity)
            at -= capacity;
    }
}
} // namespace

void Stretcher::work(const Tape& tape, int budget)
{
    const int words = bits_ >> 5;
    while (budget > 0 && stage_ != kIdle)
    {
        if (stage_ != kCompare)
        {
            const bool target = stage_ == kLoadTarget;
            const int all = target ? 2 * bits_ : bits_;
            const int n = std::min(all - cursor_, std::max((budget + 31) & ~31, 32));
            signs(tape, target ? compared_ : source_, stride_, cursor_, n, target ? targetBits_ : sourceBits_);
            cursor_ += n;
            budget -= n;
            if (cursor_ >= all)
            {
                cursor_ = 0;
                if (target)
                    targetBits_[2 * words] = targetBits_[2 * words + 1] = 0;
                stage_ = target ? kCompare : kLoadTarget;
            }
            continue;
        }
        const uint32_t score = agreement(sourceBits_, targetBits_ + (cursor_ >> 5), words, cursor_ & 31);
        if (score > bestScore_)
        {
            bestScore_ = score;
            best_ = cursor_;
        }
        budget -= 2 + (words >> 2);
        if (++cursor_ >= bits_)
            stage_ = kIdle;
    }
}

void Stretcher::render(const Tape& tape, bool frozen, float position, float size, float semitones, const uint8_t* seeds,
                       float* l, float* r)
{
    // A seed starts from the oldest sound and moves to TIME by the next seed.
    for (int k = 0; k < kBlock; ++k)
        if (seeds[k] & kSeedStart)
        {
            riseStep_ = clampf(static_cast<float>(kBlock) / static_cast<float>(std::max(sinceSeed_ + k, 1)), 0.0001f, 0.1f);
            rise_ = 0.0f;
            sinceSeed_ = -k;
        }
    sinceSeed_ = std::min(sinceSeed_ + kBlock, 1 << 28);
    rise_ = std::min(rise_ + riseStep_, 1.0f);
    position_ = position + (1.0f - rise_) * (1.0f - position);
    pitch_ = semitones;
    sizeKnob_ = size;

    if (tape.recorded < 1024)
        return;
    if (stage_ != kIdle)
        work(tape, budget_);
    if (window_[0].done() && window_[1].done())
    {
        schedule(tape, window_[0], frozen, 0);
        window_[1].renewed = true;
    }

    int at = 0;
    while (at < kBlock)
    {
        int n = kBlock - at;
        for (const Window& w : window_)
            if (! w.done())
            {
                const float edge = w.at < 1.0f ? 1.0f : 2.0f;
                if (w.at + w.slope * static_cast<float>(n) >= edge)
                    n = std::min(n, std::max(1, static_cast<int>((edge - w.at) / w.slope + 0.999f)));
            }
        for (Window& w : window_)
        {
            if (w.done())
                continue;
            alignas(16) float e[kBlock + kPad];
            const bool rising = w.at < 1.0f;
            F4 g = ramp4(rising ? w.at : 2.0f - w.at, rising ? w.slope : -w.slope);
            const F4 dg = splat(rising ? 4.0f * w.slope : -4.0f * w.slope), zero = splat(0.0f);
            for (int k = 0; k < n; k += 4)
            {
                store(e + k, vmax(g, zero));
                g = g + dg;
            }
            for (int k = n; k < ((n + 3) & ~3); ++k)
                e[k] = 0.0f;
            play(tape, {w.position, w.phase, w.step, e, 1.0f, 0.0f, tape.stereo ? 0.0f : 1.0f, 1.0f, l + at, r + at, n});
            advance(tape, w.position, w.phase, w.step, n);
            w.at += w.slope * static_cast<float>(n);
            if (w.at > 1.9999f)
                w.at = 2.0f;
            else if (rising && w.at > 0.9999f)
                w.at = std::max(w.at, 1.0f);
        }
        at += n;
        for (int i = 0; i < 2; ++i)
            if (window_[i].at >= 1.0f && ! window_[i].renewed)
            {
                window_[i].renewed = true;
                if (! window_[1 - i].done()) // the pitch has gone up since it began
                {
                    window_[2] = window_[1 - i];
                    if (window_[2].at < 1.0f)
                        window_[2].at = 2.0f - window_[2].at;
                    window_[2].slope = std::max(window_[2].slope, 1.0f / 128.0f);
                }
                schedule(tape, window_[1 - i], frozen, std::min(at, kBlock - 1));
            }
    }
}

} // namespace cirrus
