// SPDX-License-Identifier: MIT
#include "grains.h"

namespace cirrus
{

namespace
{
constexpr int kShaped = 32; // the second module's grain count
constexpr int kHeld = 1 << 28; // `remaining` of a grain that FREEZE holds: the last to be replaced

// Works out c0 + t (c1 + t (c2 + t (c3 + t c4))) for t moving in a straight line.
CIRRUS_NOINLINE void polynomial(float* out, int n, float t, float dt, const float c[5])
{
    F4 x = ramp4(t, dt);
    const F4 step = splat(4.0f * dt);
    const F4 c0 = splat(c[0]), c1 = splat(c[1]), c2 = splat(c[2]), c3 = splat(c[3]), c4 = splat(c[4]);
    for (int k = 0; k < n; k += 4)
    {
        store(out + k, c0 + x * (c1 + x * (c2 + x * (c3 + x * c4))));
        x = x + step;
    }
}

constexpr float kRound = 256.0f; // frames

// How loud grains together may get, against a single one: what is well above comes down to this.
constexpr float kLoudest = 0.75f, kLoudestCloud = 1.0f;
} // namespace

void GrainEnvelope::set(float rise, float hold, float fall)
{
    length[kRise] = rise;
    length[kHold] = hold;
    length[kFall] = fall;
    for (int i = 0; i < 3; ++i)
    {
        step[i] = 1.0f / length[i];
        // Short edges are round: the corners of a straight one tick under a low sound. That takes nothing from their speed.
        bell[i] = std::max(smooth, clamp01(2.0f - length[i] * (1.0f / kRound)));
    }
    stage = kRise;
    phase = 0.0f;
}

int GrainEnvelope::render(float* out, int n)
{
    int k = 0;
    while (k < n && stage != kDone)
    {
        const float s = step[stage];
        int m = n - k;
        const float after = phase + s * static_cast<float>(m);
        bool ends = after >= 1.0f;
        if (ends)
        {
            m = std::min(m, std::max(1, static_cast<int>((1.0f - phase) * length[stage] + 0.999f)));
            ends = phase + s * static_cast<float>(m) >= 0.99999f;
        }
        const float q = bell[stage], p = 1.0f - q;
        if (stage == kRise)
        {
            const float c[5] = {0.0f, p, 3.0f * q, -2.0f * q, 0.0f};
            polynomial(out + k, m, phase, s, c);
        }
        else if (stage == kHold)
        {
            for (int i = 0; i < m; i += 4)
                store(out + k + i, splat(1.0f));
        }
        else
        {
            const float c[5] = {0.0f, steepFall ? 0.0f : p, 3.0f * q, -2.0f * q, steepFall ? p : 0.0f};
            polynomial(out + k, m, 1.0f - phase, -s, c);
        }
        phase += s * static_cast<float>(m);
        k += m;
        if (ends)
        {
            const float late = std::max(phase - 1.0f, 0.0f) * length[stage];
            stage = static_cast<Stage>(stage + 1);
            phase = stage == kDone ? 0.0f : late * step[stage];
        }
    }
    last = k > 0 ? out[k - 1] : 0.0f;
    if (stage == kDone)
        last = 0.0f;
    for (int i = k; i < ((n + 3) & ~3); ++i)
        out[i] = 0.0f;
    return k;
}

void GrainPool::init(float sampleRate)
{
    sampleRate_ = sampleRate;
    longest_ = sampleRate * 4.0f;
    minRise_ = sampleRate * 0.0005f;
    minFall_ = sampleRate * 0.010f;
    instant_ = static_cast<int>(sampleRate * 0.005f);
    preemptive_ = static_cast<int>(sampleRate * 0.1f);
    simple_ = static_cast<int>(sampleRate * 0.025f);
    reset();
}

void GrainPool::reset()
{
    for (int i = 0; i < kMost; ++i)
    {
        grains_[i] = Grain();
        order_[i] = static_cast<uint8_t>(i);
    }
    live_ = 0;
    sinceStart_ = 1;
    nextNote_ = 0;
    sizeHint_ = 0.032f * sampleRate_;
    sinceCloud_ = 0.0f;
    cloudCount_ = 0.0f;
    cloudGain_ = evenGain_ = 1.0f;
    together_ = 0.0f;
}

int GrainPool::count() const
{
    return __builtin_popcountll(live_);
}

float GrainPool::place(const Tape& tape, int index) const
{
    const Grain& g = grains_[index];
    if (! g.active())
        return -1.0f;
    if (g.wave)
        return g.reader.mix;
    int d = tape.head - g.position;
    if (d < 0)
        d += tape.capacity();
    return static_cast<float>(d) / static_cast<float>(tape.capacity());
}

void GrainPool::pan(Grain& g, bool stereo, float pan, float gain)
{
    if (! stereo)
    {
        g.ll = (1.0f - pan) * (1.0f + pan) * gain;
        g.rl = pan * (2.0f - pan) * gain;
        g.lr = g.rr = 0.0f;
    }
    else if (pan < 0.5f)
    {
        const float p = 2.0f * pan;
        g.ll = gain;
        g.rl = 0.0f;
        g.rr = p * (2.0f - p) * gain;
        g.lr = (1.0f - p) * (1.0f + p) * gain;
    }
    else
    {
        const float p = 2.0f * (1.0f - pan);
        g.rr = gain;
        g.lr = 0.0f;
        g.ll = p * (2.0f - p) * gain;
        g.rl = (1.0f - p) * (1.0f + p) * gain;
    }
}

void GrainPool::startShaped(const Context& c, const Trigger& t, const Shape& s, Random& random)
{
    const float sizePick = s.size->pick(random, 1.0f, true);
    const bool reverse = sizePick < 0.3333333f;
    const float third = sizePick * 3.0f;
    const float shortness = std::min(1.0f, 1.025f * (reverse ? third * (2.0f - third) : 1.0f - 1.5f * (sizePick - 0.3333333f)));
    float duration = semitonesToRatio(shortness * -108.0f) * longest_;

    const int sounding = 1 + __builtin_popcountll(live_ & ((uint64_t{1} << kShaped) - 1));
    const float amplitude = 1.0f / std::sqrt(static_cast<float>(sounding));
    const float width = std::min(1.0f, s.time->randomness() + s.size->randomness() + s.shape->randomness()
                                           + s.pitch->randomness() + (1.0f - t.regularity) + s.spread);
    const float side = random.around(0.5f * static_cast<float>(sounding) * width);

    const float timePick = s.time->pick(random, 1.0f, true);
    float semitones = s.pitch->pick(random, 24.0f, false);
    float loud = amplitude;
    if (s.noteCount > 0)
    {
        const unsigned i = nextNote_++ % static_cast<unsigned>(s.noteCount);
        semitones += s.notes[i];
        loud *= s.levels[i];
    }
    const float ratio = semitonesToRatio(clampf(semitones, -60.0f, 48.0f));
    float shape = s.shape->pick(random, 1.0f, true);

    Grain& g = grains_[order_[0]];
    playGrain(g, c, t.frame);
    putAside(g);
    g.done = t.frame;
    g.wave = s.waves;
    g.share = amplitude;
    g.steal = 1.0f;
    g.stealStep = 0.0f;

    if (s.waves)
    {
        g.crush = s.crush;
        g.reader.place(s.bank, timePick + s.wavePlace);
        const float f = std::min(ratio * kWaveRoot / sampleRate_, 0.25f);
        g.reader.start(t.fraction * f, f);
        pan(g, false, side, loud);
    }
    else
    {
        const Tape& tape = *c.tape;
        const float speed = reverse ? -ratio : ratio;
        const float most = static_cast<float>(std::max(tape.recorded - 8, 0));
        const float eaten = speed - (c.frozen ? 0.0f : 1.0f); // how fast it gains on the record head
        const float usable = std::max(most - 2.0f * (kSafety + 1), 0.0f);
        float delay = timePick * usable + (kSafety + 1);
        delay -= t.fraction * eaten;
        // The longest runs from one end of what may be heard to the other. Right at the ends a grain is silent.
        if (eaten != 0.0f)
            duration = std::min(duration, usable / std::fabs(eaten));
        duration = std::max(duration, 1.0f);
        if (eaten > 0.0f)
            delay = std::max(delay, duration * eaten + kClosest);
        else if (eaten < 0.0f)
            delay = std::min(delay, most + duration * eaten);
        delay = std::max(delay, static_cast<float>(kClosest));
        g.step = stepOf(speed);
        placeOf(tape, c.frozen ? 0 : t.frame, delay, g.position, g.fraction);
        pan(g, tape.stereo, side, loud);
    }

    // The envelope: from a click, through a decay and a bell, to a swell.
    const float hold = std::max(1.0f - 3.0f * shape, 0.0f);
    shape = (shape - 0.33333333f) * 1.5f;
    if (shape < 0.0f)
        shape = 0.0f;
    else if (shape < 0.5f)
        shape = shape * shape * shape * 4.0f;
    const float fall = (1.0f - shape) * (1.0f - hold);
    g.envelope.steepFall = true;
    g.envelope.smooth = shape < 0.5f ? 2.0f * shape : 2.0f - 2.0f * shape;
    g.envelope.set(std::max(duration * shape, minRise_ * (1.0f + 3.0f * hold)), std::max(duration * hold, 2.0f),
                   std::max(duration * fall, minFall_));
    g.envelope.phase = std::min(t.fraction * g.envelope.step[0], 0.99f);
    g.remaining = static_cast<int>(duration);
    settle(g);

    sortAfterStart(c, t.frame, s.single);
}

// A start that comes sooner than the last one did finds the grain it replaces still sounding. That one ends within 3 ms in
// one of the places the shaped grains do not use.
void GrainPool::putAside(const Grain& g)
{
    constexpr int kFade = 32;
    const uint64_t free = ~live_ & (((uint64_t{1} << kMost) - 1) & ~((uint64_t{1} << kShaped) - 1));
    if (! g.active() || g.envelope.last * g.steal < 1e-4f || free == 0)
        return;
    Grain& aside = grains_[__builtin_ctzll(free)];
    aside = g;
    aside.stealStep = std::max(aside.stealStep, aside.steal * (1.0f / kFade));
    aside.remaining = kFade;
    settle(aside);
}

// Lines the grains up so that the next one to be replaced is nearly over by the time it is needed.
void GrainPool::sortAfterStart(const Context& c, int at, bool single)
{
    constexpr int kSoftest = 24; // a grain that has not ended when the next hit takes its place goes on aside
    const int interval = std::max(sinceStart_, kSoftest);
    auto grain = [&](int i) -> Grain& { return grains_[order_[i]]; };
    if (single)
    {
        std::rotate(order_, order_ + 1, order_ + kShaped);
        fadeOut(grain(0), c, at, std::min(interval, instant_));
        for (int i = 1; i < kShaped - 1; ++i)
            fadeOut(grain(i), c, at, instant_);
        sinceStart_ = 0;
        return;
    }
    int fade[4];
    if (interval < simple_)
    {
        std::rotate(order_, order_ + 1, order_ + kShaped);
        fade[0] = interval + 1;
        fade[1] = fade[2] = instant_;
        fade[3] = preemptive_;
        if (interval > instant_)
            std::swap(fade[0], fade[2]);
    }
    else
    {
        std::partial_sort(order_, order_ + 4, order_ + kShaped,
                          [this](uint8_t a, uint8_t b) { return grains_[a].remaining < grains_[b].remaining; });
        fade[0] = fade[1] = instant_;
        fade[2] = interval;
        fade[3] = preemptive_;
        if (interval > preemptive_)
            std::swap(fade[2], fade[3]);
    }
    for (int i = 0; i < 4; ++i)
        fadeOut(grain(i), c, at, fade[i]);
    sinceStart_ = 0;
}

void GrainPool::fadeOut(Grain& g, const Context& c, int at, int frames)
{
    if (! g.active() || g.remaining - std::max(at - g.done, 0) <= frames)
        return;
    playGrain(g, c, at);
    settle(g);
    frames = std::max(frames, 1);
    g.stealStep = 1.0f / static_cast<float>(frames);
    g.remaining = static_cast<int>(g.steal * static_cast<float>(frames));
}

void GrainPool::fadeAll(const Context& c, int at, int frames)
{
    each([&](Grain& g) { fadeOut(g, c, at, frames); });
}

void GrainPool::cloud(const Context& c, const Cloud& s, Random& random, Triggers& starts)
{
    const Tape& tape = *c.tape;
    const int most = tape.stereo ? 32 : 40;
    const float overlap = s.density * s.density * s.density;
    const float target = static_cast<float>(most) * overlap;
    const float chance = s.regular ? -1.0f : target / sizeHint_;
    const float space = target > 0.001f ? sizeHint_ / target : 1e30f;
    if (! s.regular)
        sinceCloud_ = -1000.0f;

    uint64_t free = ~live_ & ((uint64_t{1} << most) - 1);
    const bool chances = chance > 0.0f;
    const uint32_t lucky = chances ? static_cast<uint32_t>(std::min(chance, 1.0f) * 16777216.0f) : 0; // of 24 bits
    for (int k = 0; k < kBlock; ++k)
    {
        sinceCloud_ += 1.0f;
        const bool now = s.start && k == s.startAt;
        const bool byChance = chances && (random.word() >> 8) < lucky && target > cloudCount_;
        if (! (now || byChance || sinceCloud_ >= space) || free == 0)
            continue;
        sinceCloud_ = 0.0f;
        starts.add(k, 0.0f, s.regular ? 1.0f : 0.0f);
        const int place = 63 - __builtin_clzll(free);
        free &= ~(uint64_t{1} << place);
        Grain& g = grains_[place];

        float semitones = s.pitch, loud = 1.0f;
        if (s.noteCount > 0)
        {
            const unsigned i = nextNote_++ % static_cast<unsigned>(s.noteCount);
            semitones += s.notes[i];
            loud = s.levels[i];
        }
        const float ratio = semitonesToRatio(clampf(semitones, -60.0f, 48.0f));
        const float recorded = static_cast<float>(std::max(tape.recorded - 2 * kClosest, 0));
        float size = 0.032f * sampleRate_ * exp2Fast(4.0f * s.size); // 32 to 512 ms
        if (ratio > 1.0f)
            size = std::min(size, static_cast<float>(tape.capacity()) * 0.25f / ratio);
        size = std::max(std::min(size, recorded / (1.0f + ratio)), 32.0f);
        const float available = std::max(recorded - size * ratio - size, 0.0f);

        g = Grain();
        g.done = k;
        g.step = stepOf(ratio);
        placeOf(tape, c.frozen ? 0 : k, s.position * available + size * ratio + kClosest, g.position, g.fraction);
        const float side = 0.5f + s.spread * (random.unit() - 0.5f);
        if (tape.stereo)
        {
            const float left = side < 0.5f ? 1.0f : 2.0f * (1.0f - side), right = side < 0.5f ? 2.0f * side : 1.0f;
            g.ll = left * loud;
            g.rr = right * loud;
            g.lr = (1.0f - right) * loud;
            g.rl = (1.0f - left) * loud;
        }
        else
            pan(g, false, side, loud);

        float rise = 0.5f * size, hold = 0.0f;
        g.envelope.steepFall = false;
        g.envelope.smooth = s.window >= 0.5f ? (s.window - 0.5f) * 2.0f : 0.0f;
        if (s.window < 0.49f)
        {
            const float slope = 0.5f / (s.window + 0.01f);
            hold = size * (1.0f - 1.0f / slope);
            rise = 0.5f * size / slope;
        }
        g.envelope.set(std::max(rise, 4.0f), std::max(hold, 1.0f), std::max(rise, 4.0f));
        g.remaining = static_cast<int>(size);
        settle(g);
        sizeHint_ += 0.1f * (size - sizeHint_);
    }

    const float sounding = static_cast<float>(most - __builtin_popcountll(free));
    cloudCount_ += (sounding - cloudCount_) * (sounding > cloudCount_ ? 0.812f : 0.1495f);
    float gain = cloudCount_ > 2.0f ? 1.0f / std::sqrt(cloudCount_ - 1.0f) : 1.0f;
    gain *= crossfade(1.0f, clampf(1.0f + 2.0f * s.window, 1.0f, 2.0f), s.density);
    cloudGain_ += (gain - cloudGain_) * 0.208f;
}

void GrainPool::playGrain(Grain& g, const Context& c, int until)
{
    const int n = until - g.done;
    if (! g.active() || n <= 0)
        return;
    alignas(16) float envelope[kBlock + kPad];
    int frames;
    const bool held = g.wave && c.frozen;
    if (held) // a frozen wave grain keeps sounding at the level it had
    {
        frames = n;
        for (int k = 0; k < n; k += 4)
            store(envelope + k, splat(g.envelope.last));
        for (int k = n; k < ((n + 3) & ~3); ++k)
            envelope[k] = 0.0f;
    }
    else
        frames = g.envelope.render(envelope, n);

    if (g.stealStep > 0.0f || g.steal < 1.0f)
    {
        F4 v = ramp4(g.steal - g.stealStep, -g.stealStep);
        const F4 step = splat(-4.0f * g.stealStep), zero = splat(0.0f);
        for (int k = 0; k < frames; k += 4)
        {
            store(envelope + k, load(envelope + k) * vmax(v, zero));
            v = v + step;
        }
        g.steal -= g.stealStep * static_cast<float>(frames);
        if (g.steal <= 0.0f)
            g.envelope.stage = GrainEnvelope::kDone;
    }

    if (g.wave)
    {
        alignas(16) float x[kBlock + kPad];
        g.reader.render(x, frames, g.reader.frequency);
        if (g.crush < 16)
            crushWave(x, frames, g.crush);
        const F4 gl = splat(g.ll), gr = splat(g.rl);
        float *l = c.l + g.done, *r = c.r + g.done;
        for (int k = 0; k < frames; k += 4)
        {
            const F4 v = load(x + k) * load(envelope + k);
            store(l + k, load(l + k) + v * gl);
            store(r + k, load(r + k) + v * gr);
        }
    }
    else
    {
        const Tape& tape = *c.tape;
        // How far the grain is behind the frame that sounds, now and at the end of this stretch. FREEZE stops the record head
        // where the next block would begin: measured from there, the distance goes on without a jump when it comes and goes.
        const int moving = c.frozen ? 0 : 1;
        int behind = tape.head - 2 + Tape::kLag + (c.frozen ? kBlock : g.done) - g.position;
        const int size = tape.capacity();
        if (behind < 0)
            behind += size;
        if (behind >= size)
            behind -= size;
        const float gained = static_cast<float>(g.step) * (1.0f / 65536.0f) - static_cast<float>(moving);
        const float first = static_cast<float>(behind);
        const float limit = static_cast<float>(tape.recorded - 4);
        const float last = first - gained * static_cast<float>(frames);
        const float near = std::min(first, last) - static_cast<float>(kClosest);
        const float far = limit - std::max(first, last);
        if (near < kSafety || far < kSafety)
        {
            // Close to the record head, on either side of it: fade.
            F4 toHead = ramp4((first - kClosest) * (1.0f / kSafety), -gained * (1.0f / kSafety));
            F4 toTail = ramp4((limit - first) * (1.0f / kSafety), gained * (1.0f / kSafety));
            const F4 dh = splat(-gained * (4.0f / kSafety)), dt = splat(gained * (4.0f / kSafety));
            const F4 zero = splat(0.0f), one = splat(1.0f), two = splat(2.0f), three = splat(3.0f);
            for (int k = 0; k < frames; k += 4)
            {
                const F4 d = vmax(vmin(vmin(toHead, toTail), one), zero);
                store(envelope + k, load(envelope + k) * (d * d * (three - two * d)));
                toHead = toHead + dh;
                toTail = toTail + dt;
            }
            if (near < 0.0f || far < 0.0f)
                g.envelope.stage = GrainEnvelope::kDone;
        }
        const Run run = {g.position, g.fraction, g.step, envelope, g.ll, g.lr, g.rl, g.rr, c.l + g.done, c.r + g.done, frames};
        cirrus::play(tape, run);
        advance(tape, g.position, g.fraction, g.step, frames);
    }
    if (! held || g.stealStep > 0.0f)
        g.remaining = std::max(g.remaining - n, 0);
    g.done = until;
}

void GrainPool::play(const Context& c, int until)
{
    each([&](Grain& g) { playGrain(g, c, until); });
}

void GrainPool::hold()
{
    each([](Grain& g) {
        if (g.wave)
        {
            g.stealStep = 0.0f;
            g.kept = g.remaining;
            g.remaining = kHeld;
        }
    });
}

void GrainPool::release()
{
    for (Grain& g : grains_)
        if (g.remaining == kHeld)
            g.remaining = g.kept;
}

// Grains that read the same place at the same moment are in step: they add up in full, and many of them would be far too
// loud. Others add up like noise, with the root of their number. So the levels are summed by place, and the sums' squares
// tell how loud the grains are together, however TIME, PITCH and FREEZE have spread them.
void GrainPool::endBlock(bool cloud)
{
    constexpr int kPlaces = 128;
    constexpr int kWide = 6;  // 64 frames, 1.5 ms, for each
    constexpr int kRound = 7; // the tape goes around them again and again, each time 37 places on: neighbours by chance
    constexpr int kPitches = 16;
    alignas(16) float sums[kPlaces] = {};
    float alone[kPitches] = {}, up[kPitches] = {}, along[kPitches] = {};
    bool waves = false;
    float loudest = 0.0f;
    each([&](Grain& g) {
        g.done = 0; // a silent grain gets its place in the block when it starts
        const float level = g.share * g.envelope.last * g.steal;
        loudest = std::max(loudest, level);
        if (g.wave) // of one pitch: the sum of their arrows, but no less than chance makes of the overtones
        {
            waves = true;
            uint32_t pitch;
            std::memcpy(&pitch, &g.reader.frequency, sizeof pitch);
            const int row = static_cast<int>(pitch * 2654435761u >> 28);
            const auto sine = [](float turn) {
                const float x = turn >= 0.5f ? turn - 1.0f : turn;
                return 8.0f * x * (1.0f - 2.0f * std::fabs(x));
            };
            const float phase = g.reader.phase;
            alone[row] += level * level;
            up[row] += level * sine(phase);
            along[row] += level * sine(phase >= 0.75f ? phase - 0.75f : phase + 0.25f);
            return;
        }
        // Between two places it counts for both. In equal shares it would count for half, and the level would ripple over TIME.
        const int first = (g.position >> kWide) + (g.position >> (kWide + kRound)) * 37;
        const float over = static_cast<float>(g.position & ((1 << kWide) - 1)) * (1.0f / (1 << kWide)), under = 1.0f - over;
        sums[first & (kPlaces - 1)] += level * under * (1.3f - 0.3f * under * under);
        sums[(first + 1) & (kPlaces - 1)] += level * over * (1.3f - 0.3f * over * over);
    });
    F4 power = splat(0.0f);
    for (int i = 0; i < kPlaces; i += 4)
        power = power + load(sums + i) * load(sums + i);
    alignas(16) float four[4];
    store(four, power);
    float all = four[0] + four[1] + four[2] + four[3];
    if (waves)
        for (int i = 0; i < kPitches; ++i)
            all += std::max(alone[i], up[i] * up[i] + along[i] * along[i]);
    all -= 0.75f * loudest * loudest; // a grain by itself keeps its attack
    const float together = std::sqrt(std::max(all, 0.0f)) * (cloud ? cloudGain_ / kLoudestCloud : 1.0f / kLoudest);
    // Quick enough to go with short grains: a cloud that starts must not burst, and one that falls out of step leaves no hole.
    together_ += (together - together_) * (together > together_ ? 0.3f : 0.1f); // 2 ms, 7 ms
    const float square = together_ * together_;
    evenGain_ = 1.0f / std::sqrt(std::sqrt(1.0f + square * square));
}

} // namespace cirrus
