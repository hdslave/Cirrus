// SPDX-License-Identifier: MIT
#include "delay.h"

namespace cirrus
{

namespace
{
// Tap ratios for a clocked delay: powers of two to the left, other divisions to the right.
constexpr int kRatios = 20;
constexpr float kRatio[kRatios + 2] = {
    1.0f / 16, 1.0f / 16, 1.0f / 8, 1.0f / 8, 1.0f / 4, 1.0f / 4, 1.0f / 2, 1.0f / 2, 1.0f,      1.0f,      1.0f,
    1.0f,      1.0f / 2,  1.0f / 3, 1.0f / 4, 1.0f / 6, 1.0f / 8, 1.0f / 10, 1.0f / 12, 1.0f / 16, 1.0f / 16, 1.0f / 16};

// How fast an echo's place may glide, in frames of the tape per frame.
constexpr double kFastest = 64.0;

inline float holdOn(float& held, float x, float width)
{
    const float error = x - held;
    if (error > width)
        held = x - width;
    else if (error < -width)
        held = x + width;
    return held;
}

// Rises from 0 to 1 until `peak`, then falls back to 0 at 1. Writes n frames, `mix` of it over `floor`.
CIRRUS_NOINLINE void triangle(float* out, int n, float phase, float step, float peak, float floorLevel, float mix,
                              float edge)
{
    const float up = edge / std::max(peak, 1e-6f), down = edge / (1.0f - peak);
    F4 rising = ramp4(phase * up, step * up);
    F4 falling = ramp4((1.0f - phase) * down, -step * down);
    const F4 dr = splat(4.0f * step * up), df = splat(-4.0f * step * down);
    const F4 one = splat(1.0f), zero = splat(0.0f), m = splat(mix), base = splat(floorLevel);
    for (int k = 0; k < n; k += 4)
    {
        store(out + k, base + vmax(vmin(vmin(rising, falling), one), zero) * m);
        rising = rising + dr;
        falling = falling + df;
    }
}

struct Outline
{
    float peak, blend; // the triangle's peak; below 1 it is mixed with a square
};
inline Outline outlineOf(float shape)
{
    static constexpr float kPeak[6] = {0.0f, 0.001f, 0.01f, 0.5f, 0.75f, 0.999f};
    if (shape < 0.2f)
        return {kPeak[1], shape * 5.0f};
    const float at = shape * 5.0f;
    const int i = std::min(static_cast<int>(at), 4);
    return {kPeak[i] + (kPeak[i + 1] - kPeak[i]) * (at - static_cast<float>(i)), 1.0f};
}

inline void closeOff(float* x, int n)
{
    for (int k = n; k < ((n + 3) & ~3); ++k)
        x[k] = 0.0f;
}
} // namespace

void Delay::init(float sampleRate)
{
    sampleRate_ = sampleRate;
    timeWalk_.init(0.1f / sampleRate);
    shapeWalk_.init(0.1f / sampleRate);
    clock_ = Clock();
    clock_.average = clock_.interval[0] = clock_.interval[1] = sampleRate * 0.25f;
    clock_.longest = static_cast<int>(sampleRate * 64.0f);
    clock_.shortestFade = 1.0f / (sampleRate * 0.02f);
    clock_.longestFade = 1.0f / (sampleRate * 0.25f);
    clock_.fadeStep = clock_.shortestFade;
    clock_.jitter = sampleRate * 0.001f;
    wobble_ = 0.0f;
    reset();
}

void Delay::reset()
{
    for (int i = 0; i < kHeads; ++i)
    {
        master_[i] = slave_[i] = Head();
        slices_[i].init(1, 0.01f);
        carry_[i] = 0.0f;
    }
    for (Tap& t : taps_)
        t = Tap();
    shift_.phase = 0.0f;
    filter_[0].reset();
    filter_[1].reset();
    filterMix_ = 0.0f;
    frozen_ = false;
    fresh_ = true;
}

// Ticks further apart than the tape is long are halved until they fit, so the echoes stay in time.
void Delay::clockBlock(const uint8_t* seeds, bool taps, int tape)
{
    const int most = tape - 2 * kWindow - 4 * kBlock;
    Clock& c = clock_;
    c.turned = false;
    int last = -1;
    bool tapped = false;
    for (int k = 0; k < kBlock; ++k)
    {
        if (! (seeds[k] & kSeedStart))
            continue;
        c.since += k - last;
        last = k;
        if (c.since < (taps ? tape : c.longest) && c.since >= kBlock)
        {
            float interval = static_cast<float>(c.since);
            while (interval > static_cast<float>(most))
                interval *= 0.5f;
            const bool big = std::fabs(interval - c.interval[1]) > c.jitter;
            const bool small = std::fabs(c.average - c.interval[1]) > c.sensitivity * c.jitter;
            if (big)
            {
                c.sensitivity = 1.0f;
                c.average = interval;
            }
            else
            {
                c.average += (interval - c.average) * 0.1f;
                c.sensitivity = std::max(0.05f, c.sensitivity * 0.95f);
            }
            c.change = c.change || taps || big || small;
        }
        c.since = 0;
        tapped = taps;
    }
    c.since = std::min(c.since + kBlock - 1 - last, 1 << 28);

    if (c.change && (tapped || c.fade >= 1.0f))
    {
        ++c.rotate;
        c.interval[0] = c.interval[1];
        c.interval[1] = c.average;
        // interval[] is by age; of() turns it into the two places that stay put.
        c.fade = 0.0f;
        c.fadeStep = clampf(2.0f / c.average, c.longestFade, c.shortestFade);
        c.change = false;
        c.turned = true;
    }
    c.fadeFrom = c.fade;
    c.fade = std::min(1.0f, c.fade + c.fadeStep * kBlock);
}

int Delay::places(const Tape& tape, bool frozen, float* place, float* level) const
{
    const float scale = 1.0f / static_cast<float>(tape.capacity());
    int n = 0;
    if (frozen)
        for (const Head& h : master_)
        {
            place[n] = clamp01(static_cast<float>(h.start + h.remaining) * scale);
            level[n++] = h.remaining > 0 ? h.gain : 0.0f;
        }
    else
        for (const Tap& t : taps_)
        {
            place[n] = clamp01(static_cast<float>(t.delay) * scale);
            level[n++] = t.gain;
        }
    return n;
}

void Delay::render(const Tape& tape, const Settings& s, Random& random, float* l, float* r, Triggers& starts)
{
    starts.count = 0;
    const bool synced = s.source != kFree;
    linearFm_ += ((synced ? s.linearFm + s.expoFm : s.linearFm) - linearFm_) * 0.05f;
    const float density = holdOn(densityHeld_, clamp01(s.density + linearFm_), 0.0025f);
    const float fm = semitonesToRatio(-holdOn(fmHeld_, synced ? 0.0f : s.expoFm, 0.0025f) * 60.0f);
    const float slice = 1.005f * s.time->walk(random, timeWalk_, kBlock, 1.0f, true);
    shape_ += (0.995f * s.shape->walk(random, shapeWalk_, kBlock, 1.0f, true) - shape_) * 0.3f;

    float ratios[2], gains[2];
    if (synced)
    {
        clockBlock(s.seeds, s.source == kHand, tape.capacity());
        const float at = density * static_cast<float>(kRatios);
        const int i = std::min(static_cast<int>(at), kRatios);
        const float f = clamp01((at - static_cast<float>(i) - 0.5f) * (density < 0.5f ? 4.0f : 1.5f) + 0.5f);
        const int flip = i & 1;
        ratios[flip] = kRatio[i] * fm;
        ratios[1 - flip] = kRatio[i + 1] * fm;
        gains[flip] = 1.0f - f;
        gains[1 - flip] = f;
    }
    else
    {
        const float longest = static_cast<float>(tape.capacity() - 8);
        const float interval =
            std::max(static_cast<float>(kMinDelay), fm * longest * semitonesToRatio(-std::fabs(density - 0.5f) * 216.0f));
        float keep = 1.0f - clampf(10.0f / interval, 0.005f, 0.7f); // per frame
        for (int i = 0; i < 5; ++i)
            keep *= keep; // over 32 frames
        clock_.interval[0] = interval + (clock_.interval[0] - interval) * (fresh_ ? 0.0f : keep);
        clock_.interval[1] = clock_.interval[0];
        clock_.average = clock_.interval[0];
        clock_.fade = clock_.fadeFrom = 1.0f;
        clock_.rotate = 0;
        clock_.turned = false;
        ratios[0] = 1.0f;
        ratios[1] = 0.77f;
        wobble_ += 0.17f * kBlock / sampleRate_;
        if (wobble_ >= 1.0f)
            wobble_ -= 1.0f;
        const float x = wobble_ < 0.5f ? 4.0f * wobble_ - 1.0f : 3.0f - 4.0f * wobble_; // a rounded triangle
        const float sine = 0.5f + 0.25f * x * (3.0f - x * x);
        const float odd = clamp01((density - 0.5f) * 25.0f) * (0.25f + 0.75f * sine);
        gains[0] = 1.0f - odd * 0.2f;
        gains[1] = odd * 0.8f;
    }

    ratio_ += (s.ratio - ratio_) * (fresh_ ? 1.0f : 0.5f);
    const float pitchMix = clamp01(100.0f * (std::fabs(ratio_ - 1.0f) - 0.01f));
    shift_.move(ratio_, kWindow);

    alignas(16) float wetL[kBlock + kPad] = {}, wetR[kBlock + kPad] = {};
    if (s.frozen)
    {
        const float at = holdOn(sliceHeld_, slice, 0.0025f);
        renderSlices(tape, ratios, gains, at, shape_, pitchMix, wetL, wetR, starts);
    }
    else
    {
        multiplier_ += (slice - multiplier_) * (fresh_ ? 1.0f : 0.275f);
        renderTaps(tape, ratios, gains, multiplier_, shape_, pitchMix, wetL, wetR, starts);
    }
    frozen_ = s.frozen;
    fresh_ = false;

    // SIZE RND turns the echoes dark to the left and thin to the right.
    const float amount = std::fabs(2.0f * s.bandwidth - 1.0f);
    const float rootMix = amount * (2.0f - amount), mix = rootMix * (2.0f - rootMix);
    if (mix > 0.0f || filterMix_ > 0.0f)
    {
        const float octave = s.bandwidth < 0.5f ? -7.0f + s.bandwidth * 10.0f : -8.0f + (s.bandwidth - 0.5f) * 10.0f;
        const float f = 0.49f * exp2Fast(octave);
        filter_[0].set(f, 1.0f + 16.0f * amount * f);
        filter_[1].copy(filter_[0]);
        const float slope = (mix - filterMix_) * (1.0f / kBlock);
        float* const side[2] = {wetL, wetR};
        for (int c = 0; c < 2; ++c)
        {
            alignas(16) float x[kBlock];
            std::memcpy(x, side[c], sizeof x);
            if (s.bandwidth < 0.5f)
                filter_[c].process<false>(x, kBlock);
            else
                filter_[c].process<true>(x, kBlock);
            F4 m = ramp4(filterMix_ + slope, slope);
            const F4 dm = splat(4.0f * slope);
            for (int k = 0; k < kBlock; k += 4)
            {
                const F4 dry = load(side[c] + k);
                store(side[c] + k, dry + (load(x + k) - dry) * m);
                m = m + dm;
            }
        }
        filterMix_ = mix;
        if (mix <= 0.0f)
        {
            filter_[0].reset();
            filter_[1].reset();
        }
    }
    for (int k = 0; k < kBlock; k += 4)
    {
        store(l + k, load(l + k) + load(wetL + k));
        store(r + k, load(r + k) + load(wetR + k));
    }
}

// Plays what was recorded `delay` frames ago, that delay moving by `drift` a frame, from frame `at` of the block on.
void Delay::playAt(const Tape& tape, double delay, double drift, bool frozen, int at, int frames, const float* envelope,
                   float pitchMix, float* l, float* r)
{
    const double limit = tape.recorded - 8;
    const int moving = frozen ? 0 : 1;
    auto run = [&](double from, double perFrame, int k, int n, const float* e) {
        const double to = from + perFrame * n;
        if (std::max(from, to) > limit || std::min(from, to) < (frozen ? 2.0 : 1.0 + kBlock))
            return;
        Run x;
        placeOf(tape, moving * k, from, x.position, x.phase);
        x.step = static_cast<int32_t>((moving - perFrame) * 65536.0);
        x.envelope = e;
        x.ll = 1.0f;
        x.lr = 0.0f;
        x.rl = tape.stereo ? 0.0f : 1.0f;
        x.rr = 1.0f;
        x.outL = l + k;
        x.outR = r + k;
        x.frames = n;
        play(tape, x);
    };

    alignas(16) float e[kBlock + kPad];
    if (pitchMix < 1.0f)
    {
        const F4 level = splat(1.0f - pitchMix);
        for (int k = 0; k < frames; k += 4)
            store(e + k, load(envelope + k) * level);
        closeOff(e, frames);
        run(delay, drift, at, frames, e);
    }
    if (pitchMix <= 0.0f)
        return;
    const F4 level = splat(pitchMix);
    for (int i = 0; i < shift_.stretches; ++i)
    {
        const ShiftWindow::Stretch& w = shift_.stretch[i];
        const int from = std::max(at, w.from), to = std::min(at + frames, w.from + w.frames), n = to - from;
        if (n <= 0)
            continue;
        const double here = delay + drift * (from - at) + kWindow / 2;
        const double least = kWindow + kBlock + 2;
        const double base = std::max(here, least), end = std::max(here + drift * n, least);
        const double perFrame = (end - base) / n - (ratio_ - 1.0);
        const float moved = (ratio_ - 1.0f) * static_cast<float>(from - w.from);
        for (int head = 0; head < 2; ++head)
        {
            const float* window = (head ? shift_.b : shift_.a) + from;
            for (int k = 0; k < n; k += 4)
                store(e + k, load(envelope + (from - at) + k) * load(window + k) * level);
            closeOff(e, n);
            run(base - static_cast<double>((head ? w.offsetB : w.offsetA) + moved), perFrame, from, n, e);
        }
    }
}

void Delay::renderTaps(const Tape& tape, const float ratios[2], const float gains[2], float multiplier, float shape,
                       float pitchMix, float* l, float* r, Triggers& starts)
{
    if (frozen_)
        for (Tap& t : taps_)
            t = Tap();
    if (clock_.turned)
        for (int i = 0; i < 4; ++i)
            taps_[clock_.newest() * 4 + i] = Tap();

    const float m = clampf(multiplier * 15.0f + 1.0f, 1.0f, 16.0f);
    const int whole = std::min(static_cast<int>(m), 15);
    const float part = clamp01(0.5f + 8.0f * (m - static_cast<float>(whole) - 0.5f));
    const Outline o = outlineOf(shape);
    const double longest = std::max(tape.capacity() - 8, kMinDelay);

    float loudest = 0.0f;
    int loudestTap = -1, loudestStart = -1;
    for (int t = 0; t < kTaps; ++t)
    {
        const int place = t >> 2, which = (t >> 1) & 1, second = t & 1;
        const int i = 2 * which + ((whole & 1) ? second : 1 - second) + place * 4;
        Tap& tap = taps_[i];
        const double target = std::min(
            std::max(static_cast<double>(clock_.of(place)) * ratios[which] * (whole + second), static_cast<double>(kMinDelay)),
            longest);
        const float base = gains[which] * (second ? part : 1.0f - part);
        const float to = base * clock_.gain(place, clock_.fade);
        const float from = tap.gain;
        const double start = from > 0.0f ? tap.delay : target;
        const double drift = (target - start) * (1.0 / kBlock);

        // The tremolo keeps running while a tap is silent, so that it is in step when it returns.
        const float step = static_cast<float>(1.0 / target);
        alignas(16) float e[kBlock + kPad];
        const bool sounds = to > 0.0f || from > 0.0f;
        int at = 0, wrapped = -1;
        while (at < kBlock)
        {
            int n = kBlock - at;
            if (tap.phase + step * static_cast<float>(n) >= 1.0f)
                n = std::min(n, std::max(1, static_cast<int>((1.0f - tap.phase) / step + 0.999f)));
            if (sounds)
                triangle(e + at, n, tap.phase, step, o.peak, 1.0f - o.blend, o.blend, 1.0f);
            tap.phase += step * static_cast<float>(n);
            at += n;
            if (tap.phase >= 0.99999f)
            {
                tap.phase = std::max(tap.phase - 1.0f, 0.0f);
                wrapped = at < kBlock ? at : kBlock - 1;
            }
        }
        if (to > loudest)
        {
            loudest = to;
            loudestTap = i;
            loudestStart = wrapped;
        }
        if (sounds)
        {
            const float slope = (to - from) * (1.0f / kBlock);
            F4 g = ramp4(from + slope, slope);
            const F4 dg = splat(4.0f * slope);
            for (int k = 0; k < kBlock; k += 4)
            {
                store(e + k, load(e + k) * g);
                g = g + dg;
            }
            if (std::fabs(drift) <= kFastest)
                playAt(tape, start, drift, false, 0, kBlock, e, pitchMix, l, r);
            else // too far to glide in one block: from the old place to the new one
            {
                alignas(16) float in[kBlock + kPad] = {}, out[kBlock + kPad] = {};
                F4 mix = ramp4(1.0f / kBlock, 1.0f / kBlock);
                const F4 dm = splat(4.0f / kBlock);
                for (int k = 0; k < kBlock; k += 4)
                {
                    store(in + k, load(e + k) * mix);
                    store(out + k, load(e + k) - load(in + k));
                    mix = mix + dm;
                }
                playAt(tape, start, 0.0, false, 0, kBlock, out, pitchMix, l, r);
                playAt(tape, target, 0.0, false, 0, kBlock, in, pitchMix, l, r);
            }
        }
        tap.delay = target;
        tap.gain = to;
    }
    if (loudestTap >= 0 && loudestStart >= 0)
        starts.add(loudestStart, 0.0f, 1.0f);
}

void Delay::renderSlices(const Tape& tape, const float ratios[2], const float gains[2], float slice, float shape,
                         float pitchMix, float* l, float* r, Triggers& starts)
{
    if (! frozen_)
        for (int i = 0; i < kHeads; ++i)
            master_[i] = slave_[i] = Head();
    if (clock_.turned)
        for (int i = 0; i < 2; ++i)
        {
            const int h = clock_.newest() * 2 + i;
            master_[h] = slave_[h] = Head();
        }

    const Outline o = outlineOf(shape);
    // The second head only sounds around the middle of SHAPE, where the two cross over evenly.
    const float around = 1.0f - std::fabs(shape * 5.0f - 3.0f);
    const float slaveLevel = std::max(around, 0.0f);
    const int usable = std::max(tape.recorded - kMinDelay - 8, kBlock);

    for (int i = 0; i < kHeads; ++i)
    {
        const int place = i >> 1, which = i & 1;
        Head &m = master_[i], &s = slave_[i];
        int at = 0, slaveStart = -1;
        while (at < kBlock)
        {
            Head* next = nullptr;
            if (m.remaining == 0)
                next = &m;
            else if (m.remaining == m.middle && slaveStart != at)
            {
                next = &s;
                slaveStart = at;
            }
            if (next != nullptr)
            {
                const float exact = std::max(clock_.of(place) * ratios[which], 64.0f) + (next == &m ? carry_[i] : 0.0f);
                const int length = std::min(static_cast<int>(exact), usable);
                if (next == &m)
                    carry_[i] = length < usable ? exact - static_cast<float>(length) : 0.0f;
                const int count = std::max(usable / length, 1);
                if (slices_[i].steps != count)
                    slices_[i].init(count, 0.01f * static_cast<float>(count));
                next->start = length * slices_[i].process(slice) + kMinDelay;
                next->remaining = length;
                next->middle = length >> 1;
                next->phase = 0.0f;
                next->step = 1.0f / static_cast<float>(length);
                next->gain = gains[which] * clock_.gain(place, clock_.fade);
                if (next == &m && place == clock_.newest() && gains[which] >= 0.5f)
                    starts.add(at, 0.0f, 1.0f);
            }
            int n = std::min(kBlock - at, m.remaining);
            if (m.remaining > m.middle)
                n = std::min(n, m.remaining - m.middle);
            if (s.remaining > 0)
                n = std::min(n, s.remaining);

            alignas(16) float e[kBlock + kPad];
            if (m.gain > 0.0f)
            {
                if (o.blend < 1.0f)
                {
                    alignas(16) float square[kBlock + kPad];
                    triangle(square, n, m.phase, m.step, 0.5f, 0.0f, 1.0f - o.blend, 100.0f);
                    triangle(e, n, m.phase, m.step, o.peak, 0.0f, o.blend, 1.0f);
                    for (int k = 0; k < n; k += 4)
                        store(e + k, load(e + k) + load(square + k));
                }
                else
                    triangle(e, n, m.phase, m.step, o.peak, 0.0f, 1.0f, 1.0f);
                for (int k = 0; k < n; ++k)
                    e[k] *= m.gain;
                closeOff(e, n);
                playAt(tape, m.start + m.remaining, -1.0, true, at, n, e, pitchMix, l, r);
            }
            if (s.remaining > 0)
            {
                if (s.gain * slaveLevel > 0.0f)
                {
                    triangle(e, n, s.phase, s.step, 0.5f, 0.0f, s.gain * slaveLevel, 1.0f);
                    closeOff(e, n);
                    playAt(tape, s.start + s.remaining, -1.0, true, at, n, e, pitchMix, l, r);
                }
                s.remaining -= n;
                s.phase += s.step * static_cast<float>(n);
            }
            m.remaining -= n;
            m.phase += m.step * static_cast<float>(n);
            at += n;
        }
    }
}

} // namespace cirrus
