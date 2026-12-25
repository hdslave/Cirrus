// SPDX-License-Identifier: MIT
#include "fx.h"

namespace cirrus
{

namespace
{
constexpr float kDiffusion = 0.625f;

// w = x + g * old; out = old - g * w, for a whole block. The line is never read closer than a block behind the place that
// is written.
CIRRUS_NOINLINE void allPass(Line& line, int delay, float g, float* x)
{
    const float* const old = line.before(delay);
    float* const w = line.data + line.at;
    const F4 k = splat(g);
    for (int i = 0; i < kBlock; i += 4)
    {
        const F4 o = load(old + i), v = load(x + i) + o * k;
        store(w + i, v);
        store(x + i, o - v * k);
    }
    line.written();
}

// Adds `level` times what the line held `delay` frames ago, in between frames.
CIRRUS_NOINLINE void addFrom(Line& line, float delay, const Ramp::Line& level, const float* x, float* out)
{
    const int whole = static_cast<int>(delay);
    const F4 f = splat(delay - static_cast<float>(whole)), dg = splat(4.0f * level.step);
    F4 g = ramp4(level.at(1), level.step);
    if (line.stale)
        line.freshen(whole + 1, kBlock + 1);
    const float* later = line.before(whole + 1); // the older of the two neighbours
    for (int i = 0; i < kBlock; i += 4)
    {
        const F4 b = load(later + i), a = load(later + i + 1);
        store(out + i, load(x + i) + (a + (b - a) * f) * g);
        g = g + dg;
    }
}

// For lines whose all-passes read `length` frames back: true while there is more to wipe.
CIRRUS_NOINLINE bool freshen(Line* line, const int* length, int count)
{
    bool more = false;
    for (int i = 0; i < count; ++i)
    {
        line[i].freshen(length[i], kBlock);
        more = more || line[i].stale;
    }
    return more;
}

} // namespace

// ---------------------------------------------------------------- reverb

namespace
{
constexpr int kRoom[10] = {150, 214, 319, 527, 2182, 2690, 4501, 2525, 2197, 6312}; // frames at 48 kHz
inline int scaled(int frames, float scale) { return static_cast<int>(static_cast<float>(frames) * scale + 0.5f); }
} // namespace

size_t Reverb::floatsNeeded(float sampleRate)
{
    size_t n = 0;
    for (int l : kRoom)
        n += static_cast<size_t>(Line::floatsFor(scaled(l, sampleRate / 48000.0f) + 4));
    return n;
}

void Reverb::init(float sampleRate, float* memory)
{
    sampleRate_ = sampleRate;
    scale_ = sampleRate / 48000.0f;
    for (int i = 0; i < kLines; ++i)
    {
        length_[i] = std::max(scaled(kRoom[i], scale_), kBlock + 2);
        const int longest = scaled(kRoom[i], scale_) + 4;
        line_[i].place(memory, longest);
        memory += Line::floatsFor(longest);
    }
    clear();
}

void Reverb::clear()
{
    for (Line& line : line_)
        line.clear();
    // The first is short, and also written behind the place where it is read.
    std::memset(line_[0].data, 0, sizeof(float) * static_cast<size_t>(line_[0].size + Line::kGuard));
    line_[0].stale = false;
    stale_ = true;
    slow_ = Lfo();
    slower_ = Lfo();
    lp1_ = lp2_ = 0.0f;
    send_.now = 0.0f;
    quiet_ = 1000;
}

void Reverb::process(const float* l, const float* r, float send, float time, float tone, float* outL, float* outR)
{
    if (sleeping() && ((send <= 0.0f && send_.now <= 0.0f) || peakOfBlock(l, r) < 1e-5f))
    {
        send_.now = send;
        time_.now = time;
        std::memset(outL, 0, sizeof(float) * kBlock);
        std::memset(outR, 0, sizeof(float) * kBlock);
        return;
    }
    if (stale_)
        stale_ = freshen(line_, length_, kLines);
    const float slow = slow_.step(0.5f * kBlock / sampleRate_), slower = slower_.step(0.3f * kBlock / sampleRate_);

    alignas(16) float in[kBlock];
    const Ramp::Line s = send_.to(send);
    F4 level = ramp4(s.at(1), s.step);
    const F4 slope = splat(4.0f * s.step);
    for (int i = 0; i < kBlock; i += 4)
    {
        store(in + i, (load(l + i) + load(r + i)) * level);
        level = level + slope;
    }
    for (int i = 0; i < 4; ++i)
        allPass(line_[i], length_[i], kDiffusion, in);

    // Smears the first all-pass by copying a moving place in it further back.
    {
        const float delay = (10.0f + 80.0f * slow) * scale_ + kBlock;
        const int whole = static_cast<int>(delay);
        const F4 f = splat(delay - static_cast<float>(whole));
        const float* older = line_[0].before(whole + 1);
        alignas(16) float copy[kBlock];
        for (int i = 0; i < kBlock; i += 4)
        {
            const F4 b = load(older + i), a = load(older + i + 1);
            store(copy + i, a + (b - a) * f);
        }
        const int back = static_cast<int>(100.0f * scale_) + kBlock;
        int p = line_[0].at - back;
        if (p < 0)
            p += line_[0].size;
        const int first = std::min(kBlock, line_[0].size - p);
        std::memcpy(line_[0].data + p, copy, sizeof(float) * static_cast<size_t>(first));
        std::memcpy(line_[0].data, copy + first, sizeof(float) * static_cast<size_t>(kBlock - first));
        if (p < Line::kGuard || first < kBlock)
            std::memcpy(line_[0].data + line_[0].size, line_[0].data, sizeof(float) * Line::kGuard);
    }

    // Two lines feed each other.
    float *const x = outL, *const y = outR;
    const Ramp::Line back = time_.to(time);
    addFrom(line_[9], 6261.0f * scale_ + 50.0f * scale_ * slower, back, in, x);
    addFrom(line_[6], 4460.0f * scale_ + 40.0f * scale_ * slow, back, in, y);
    lowPasses(x, y, lp1_, lp2_, tone);
    allPass(line_[4], length_[4], -kDiffusion, x);
    allPass(line_[5], length_[5], kDiffusion, x);
    allPass(line_[7], length_[7], kDiffusion, y);
    allPass(line_[8], length_[8], -kDiffusion, y);
    line_[6].write(x);
    line_[9].write(y);

    F4 peak = splat(0.0f);
    for (int i = 0; i < kBlock; i += 4)
        peak = vmax(peak, vmax(vabs(load(outL + i)), vabs(load(outR + i))));
    if (peakOf(peak) > 2e-6f || peakOfBlock(l, r) >= 1e-5f)
        quiet_ = 0;
    else
        ++quiet_;
}

// ---------------------------------------------------------------- diffusion

namespace
{
constexpr int kSmear[8] = {126, 180, 269, 444, 151, 205, 245, 405}; // frames at 32 kHz
constexpr float kFill = 1.0f / 16.0f; // in one block
}

size_t Diffuser::floatsNeeded(float sampleRate)
{
    size_t n = 0;
    for (int l : kSmear)
        n += static_cast<size_t>(Line::floatsFor(scaled(l, sampleRate / 32000.0f)));
    return n;
}

void Diffuser::init(float sampleRate, float* memory)
{
    for (int i = 0; i < 8; ++i)
    {
        length_[i] = std::max(scaled(kSmear[i], sampleRate / 32000.0f), kBlock);
        line_[i].place(memory, scaled(kSmear[i], sampleRate / 32000.0f));
        memory += Line::floatsFor(scaled(kSmear[i], sampleRate / 32000.0f));
    }
    amount_.now = 0.0f;
}

void Diffuser::process(float* l, float* r, float amount)
{
    if (amount <= 0.0f && amount_.now <= 0.0f)
        return;
    if (amount_.now <= 0.0f)
    {
        for (Line& line : line_)
            line.clear();
        stale_ = true;
        in_.now = 0.0f;
    }
    if (stale_)
        stale_ = freshen(line_, length_, 8);
    // The empty lines are filled softly: they would repeat the edge where the sound sets in. Until then the sound itself
    // stays, or there would be a hole.
    const bool fills = in_.now < 1.0f;
    const Ramp::Line in = in_.to(std::min(in_.now + kFill, 1.0f));
    const Ramp::Line a = amount_.to(amount * in_.now);
    float* const side[2] = {l, r};
    for (int c = 0; c < 2; ++c)
    {
        alignas(16) float x[kBlock];
        std::memcpy(x, side[c], sizeof x);
        if (fills)
        {
            F4 g = ramp4(in.at(1), in.step);
            const F4 dg = splat(4.0f * in.step);
            for (int i = 0; i < kBlock; i += 4)
            {
                store(x + i, load(x + i) * g);
                g = g + dg;
            }
        }
        for (int i = 0; i < 4; ++i)
            allPass(line_[4 * c + i], length_[4 * c + i], kDiffusion, x);
        F4 m = ramp4(a.at(1), a.step);
        const F4 dm = splat(4.0f * a.step);
        for (int i = 0; i < kBlock; i += 4)
        {
            const F4 dry = load(side[c] + i);
            store(side[c] + i, dry + (load(x + i) - dry) * m);
            m = m + dm;
        }
    }
}

// ---------------------------------------------------------------- pitch

void ShiftWindow::move(float ratio, float window)
{
    // The heads jump back by a whole window while they are silent.
    const float step = (ratio - 1.0f) / window;
    stretches = 0;
    int at = 0;
    while (at < kBlock)
    {
        const float other = phase >= 0.5f ? phase - 0.5f : phase + 0.5f;
        int n = kBlock - at;
        // As far as neither head leaves its window.
        const float high = std::max(phase, other), low = std::min(phase, other);
        if (stretches < 2)
        {
            if (step > 0.0f && high + step * static_cast<float>(n) >= 1.0f)
                n = std::min(n, std::max(1, static_cast<int>((1.0f - high) / step + 0.999f)));
            else if (step < 0.0f && low + step * static_cast<float>(n) < 0.0f)
                n = std::min(n, std::max(1, static_cast<int>(low / -step + 0.999f)));
        }
        if (sizeA <= 0.0f)
            sizeA = window;
        if (sizeB <= 0.0f)
            sizeB = window;
        stretch[stretches++] = {at, n, sizeA, sizeB, phase * sizeA, other * sizeB};
        const F4 from = splat(phase), slope = splat(step), one = splat(1.0f), two = splat(2.0f), zero = splat(0.0f), four = splat(4.0f);
        F4 i = ramp4(0.0f, 1.0f);
        for (int k = 0; k < n; k += 4) // what goes past n is written again by the next stretch
        {
            const F4 p = two * (from + slope * i), t = vmax(vmin(vmin(p, two - p), one), zero);
            store(a + at + k, t);
            store(b + at + k, one - t);
            i = i + four;
        }
        const float before = phase;
        phase += step * static_cast<float>(n);
        if (phase >= 1.0f || phase < 0.0f)
            sizeA = window;
        else if ((before < 0.5f) != (phase < 0.5f))
            sizeB = window;
        while (phase >= 1.0f)
            phase -= 1.0f;
        while (phase < 0.0f)
            phase += 1.0f;
        at += n;
    }
}

CIRRUS_NOINLINE void Ending::keep(const float* l, const float* r)
{
    for (int k = 0; k < kBlock; k += 4)
    {
        store(past_[0] + block_ * kBlock + k, load(l + k));
        store(past_[1] + block_ * kBlock + k, load(r + k));
    }
    block_ = (block_ + 1) % (kFrames / kBlock);
}

void Ending::begin(const float* l, const float* r, int n)
{
    constexpr float kFarthest = 0.2f, kLeast = 1.0f / (2 * kBlock);
    constexpr float kLow = 0.21f; // the bend of a 1.5 kHz sine against its slope
    bendStep_ = kLeast;
    for (int c = 0; c < 2; ++c)
    {
        const float* const now = c == 0 ? l : r;
        float* const back = back_[c];
        for (int k = 0; k < n; ++k)
            back[k] = now[n - 1 - k];
        for (int k = n; k < kFrames; ++k)
            back[k] = past_[c][(block_ * kBlock + kFrames - 1 - (k - n)) % kFrames];
        // Backwards means a corner, which ticks on a low sound. There the way it was going is added and dies away. It moves
        // the wave by 4/27 of its slope and length at most, so a steep one has to be short. A bright sound hides the corner.
        float steep = 1e-9f, bent = 0.0f;
        for (int k = 0; k < 16; ++k)
        {
            steep += std::fabs(back[k] - back[k + 1]);
            bent += std::fabs(back[k] - 2.0f * back[k + 1] + back[k + 2]);
        }
        const float low = clamp01(2.0f - bent / (steep * kLow));
        bend_[c] = clampf(2.0f * low * (back[0] - back[1]), -1.0f, 1.0f);
        bendStep_ = std::max(bendStep_, std::fabs(bend_[c]) * (4.0f / (27.0f * kFarthest)));
    }
    done_ = 0;
}

CIRRUS_NOINLINE void Ending::process(float* l, float* r, int frames, bool over)
{
    const F4 zero = splat(0.0f), one = splat(1.0f), two = splat(2.0f), three = splat(3.0f), four = splat(4.0f);
    const F4 step = splat(1.0f / kFrames), bendStep = splat(bendStep_), bl = splat(bend_[0]), br = splat(bend_[1]);
    F4 at = ramp4(static_cast<float>(done_ + 1), 1.0f);
    const int most = std::min(frames, kFrames - done_);
    const float* const backL = back_[0] + done_ + 1;
    const float* const backR = back_[1] + done_ + 1;
    for (int k = 0; k < most; k += 4)
    {
        const F4 t = vmax(one - at * step, zero), w = t * t * (three - two * t);
        const F4 u = vmax(one - at * bendStep, zero), bend = at * u * u;
        const F4 rest = over ? one - w : one;
        store(l + k, load(l + k) * rest + load(backL + k) * w + bl * bend);
        store(r + k, load(r + k) * rest + load(backR + k) * w + br * bend);
        at = at + four;
    }
    done_ += most;
}

void PitchShifter::init(float sampleRate, int16_t* memory)
{
    tape_.data = memory;
    tape_.words = 2 * kFrames;
    tape_.stereo = true;
    scale_ = std::min(sampleRate / 32000.0f, 1.9f);
    used_ = true;
    clear();
}

void PitchShifter::clear()
{
    if (used_)
        std::memset(tape_.data, 0, wordsNeeded() * sizeof(int16_t));
    used_ = false;
    tape_.forget();
    tape_.recorded = kFrames;
    mix_ = 0.0f;
    size_ = 2047.0f * scale_;
    window_.phase = 0.0f;
}

void PitchShifter::process(float* l, float* r, float ratio, float size, float mix, bool dither)
{
    size_ += ((128.0f + 1919.0f * size * size * size) * scale_ - size_) * 0.05f;
    used_ = true;
    // It comes in and goes out over a few milliseconds.
    const float from = mix_;
    mix_ += clampf(mix - mix_, -kShiftFade, kShiftFade);
    // While nothing listens the tape only has to have something on it, and only high shifts read the slower rings.
    tape_.write(l, r, kClean, 1.0f, 1.0f, dither && (mix > 0.0f || mix_ > 0.0f), ratio > 1.4f && mix > 0.0f);
    if (mix_ <= 0.0f && from <= 0.0f)
        return;
    // A new pitch, or a new SIZE, changes how fast the heads move and never where they are.
    const float ahead = std::max(ratio - 1.0f, 0.0f) * kBlock;
    if (from <= 0.0f) // not heard before this block
    {
        window_.sizeA = window_.sizeB = 0.0f;
        ahead_ = ahead;
    }
    const float slide = (ahead - ahead_) * (1.0f / kBlock), speed = (ratio - 1.0f) / size_;
    window_.move(ratio, size_);
    alignas(16) float outL[kBlock + kPad] = {}, outR[kBlock + kPad] = {}, e[kBlock + kPad];
    for (int i = 0; i < window_.stretches; ++i)
    {
        const ShiftWindow::Stretch& w = window_.stretch[i];
        for (int head = 0; head < 2; ++head)
        {
            const float* window = (head ? window_.b : window_.a) + w.from;
            for (int k = 0; k < w.frames; k += 4)
                store(e + k, load(window + k));
            for (int k = w.frames; k < ((w.frames + 3) & ~3); ++k)
                e[k] = 0.0f;
            const float size = head ? w.sizeB : w.sizeA;
            const float delay =
                std::max(size - (head ? w.offsetB : w.offsetA), 0.0f) + ahead_ + slide * static_cast<float>(w.from) + kBlock + 2 + Tape::kLag;
            Run x;
            placeOf(tape_, w.from, std::min(delay, static_cast<float>(kFrames - kBlock - 8)), x.position, x.phase);
            x.step = stepOf(1.0f + speed * size - slide);
            x.envelope = e;
            x.ll = x.rr = 1.0f;
            x.lr = x.rl = 0.0f;
            x.outL = outL + w.from;
            x.outR = outR + w.from;
            x.frames = w.frames;
            play(tape_, x);
        }
    }
    ahead_ = ahead;
    crossBlocks(l, outL, from, mix_);
    crossBlocks(r, outR, from, mix_);
}

// ---------------------------------------------------------------- tape machine

void TapeMachine::clear()
{
    std::memset(line_, 0, sizeof line_);
    lp_[0] = lp_[1] = 0.0f;
}

void TapeMachine::init(float sampleRate)
{
    clear();
    at_ = filled_ = 0;
    tone_ = 0.6f;
    drift_ = wow_ = flutter_ = Lfo();
    driftSpeed_ = 0.125f;
    hertz_ = 1.0f / sampleRate;
    scale_ = std::min(sampleRate / 24000.0f, 4.0f);
    delay_.now = scale_;
    mix_.now = 0.0f;
}

void TapeMachine::process(float* l, float* r, float amount, Random& random)
{
    if (amount <= 0.0f && mix_.now <= 0.0f)
    {
        filled_ = 0;
        return;
    }
    if (filled_ < kFill)
        ++filled_;
    const float before = drift_.phase;
    const float unsteady = drift_.step(driftSpeed_ * hertz_ * kBlock);
    if (drift_.phase >= 0.25f && before < 0.25f)
        driftSpeed_ = 0.05f + random.unit() * 0.2f;
    const float faster = 0.5f + 1.5f * unsteady * unsteady;
    const float depth = 1.0f - 0.4f * unsteady;
    const float wow = wow_.step(0.23f * hertz_ * kBlock * faster);
    const float flutter = flutter_.step(1.99f * hertz_ * kBlock);
    const Ramp::Line d = delay_.to((1.0f + (105.0f * wow + 17.0f * flutter) * depth) * scale_);
    const Ramp::Line m = mix_.to(filled_ < kFill ? 0.0f : mix_.now + clampf(amount - mix_.now, -0.125f, 0.125f));
    float* const side[2] = {l, r};
    for (int c = 0; c < 2; ++c)
    {
        float* const line = line_[c];
        float s = lp_[c];
        for (int k = 0; k < kBlock; ++k)
        {
            const int w = (at_ + k) & (kFrames - 1);
            const float x = side[c][k];
            line[w] = x;
            const float delay = d.at(k + 1);
            const int whole = static_cast<int>(delay);
            const float f = delay - static_cast<float>(whole);
            const float a = line[(w - whole) & (kFrames - 1)], b = line[(w - whole - 1) & (kFrames - 1)];
            s += tone_ * (a + (b - a) * f - s);
            side[c][k] = x + (s - x) * m.at(k + 1);
        }
        lp_[c] = s;
    }
    at_ = (at_ + kBlock) & (kFrames - 1);
}

} // namespace cirrus
