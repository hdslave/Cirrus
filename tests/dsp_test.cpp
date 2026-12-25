// SPDX-License-Identifier: MIT
//
// The sound engine by itself: what it must do exactly, and what each mode must at least do.
#include "measure.h"
#include "weather.h"
#include "dsp/engine.h"
#include "packing.h"

#include <complex>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string>

using namespace cirrus;

namespace
{
int failures = 0, checks = 0;
void check(bool ok, const std::string& what)
{
    ++checks;
    if (! ok)
    {
        ++failures;
        std::printf("FAIL  %s\n", what.c_str());
    }
}
// --part I N runs every Nth piece of the tests, from piece I on (1 .. N), so that parts can run side by side.
int gPart = 0, gParts = 1, gPiece = 0;
bool mine()
{
    return gPiece++ % gParts == gPart;
}
void choosePart(const char* part, const char* parts)
{
    gParts = std::max(std::atoi(parts), 1);
    gPart = std::atoi(part) - 1;
}

std::string f(const char* format, double a, double b = 0, double c = 0)
{
    char s[256];
    std::snprintf(s, sizeof s, format, a, b, c);
    return s;
}

constexpr double kRate = 44100.0;
using Buffer = std::vector<float>;
struct Stereo
{
    Buffer l, r;
    explicit Stereo(size_t n = 0) : l(n), r(n) {}
};
float rms(const Buffer& x, size_t from, size_t to)
{
    double s = 0;
    for (size_t i = from; i < to; ++i)
        s += static_cast<double>(x[i]) * x[i];
    return static_cast<float>(std::sqrt(s / static_cast<double>(std::max<size_t>(to - from, 1))));
}
float peak(const Buffer& x, size_t from, size_t to)
{
    float m = 0;
    for (size_t i = from; i < to; ++i)
        m = std::max(m, std::fabs(x[i]));
    return m;
}
bool finite(const Stereo& x)
{
    for (size_t i = 0; i < x.l.size(); ++i)
        if (! std::isfinite(x.l[i]) || ! std::isfinite(x.r[i]))
            return false;
    return true;
}

// Plucked notes with some noise: something every mode can work with.
Stereo music(double seconds)
{
    Stereo s(static_cast<size_t>(seconds * kRate));
    Random random;
    static const double kNotes[8] = {220.0, 329.63, 440.0, 277.18, 554.37, 164.81, 246.94, 369.99};
    for (size_t i = 0; i < s.l.size(); ++i)
    {
        const double t = static_cast<double>(i) / kRate;
        const int n = static_cast<int>(t * 4.0);
        const double u = t * 4.0 - n, e = std::exp(-u * 4.0) * std::min(u * 200.0, 1.0);
        const double w = 2.0 * 3.141592653589793 * kNotes[n % 8] * t;
        const double x = 0.45 * e * (std::sin(w) + 0.4 * std::sin(2 * w) + 0.2 * std::sin(3 * w)) + 0.01 * static_cast<double>(random.centred());
        s.l[i] = static_cast<float>(x);
        s.r[i] = static_cast<float>(0.8 * x + 0.1 * e * std::sin(1.5 * w));
    }
    return s;
}

// Runs the engine over a signal. `at` is called before the frame it gets.
Stereo run(Engine& e, const Stereo& in, const std::vector<int>& splits, const std::function<void(size_t)>& at = {},
           bool inPlace = false)
{
    Stereo out(in.l.size());
    size_t i = 0, k = 0;
    while (i < in.l.size())
    {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(splits[k++ % splits.size()]), in.l.size() - i));
        if (at)
            at(i);
        if (inPlace)
        {
            std::copy(in.l.begin() + static_cast<long>(i), in.l.begin() + static_cast<long>(i) + n, out.l.begin() + static_cast<long>(i));
            std::copy(in.r.begin() + static_cast<long>(i), in.r.begin() + static_cast<long>(i) + n, out.r.begin() + static_cast<long>(i));
            e.process(&out.l[i], &out.r[i], &out.l[i], &out.r[i], n);
        }
        else
            e.process(&in.l[i], &in.r[i], &out.l[i], &out.r[i], n);
        i += static_cast<size_t>(n);
    }
    return out;
}

struct Rig
{
    std::unique_ptr<Engine> engine{new Engine};
    explicit Rig(const Controls& c)
    {
        engine->controls = c;
        if (! engine->init(kRate))
            std::abort();
        engine->song({0.0, 2.0 / kRate, false});
    }
    Engine* operator->() { return engine.get(); }
    Engine& operator*() { return *engine; }
};

const char* const kModeNames[kModes] = {"GRAIN", "DELAY", "SWARM", "STRETCH", "LOOP", "SPECTRAL"};

// ---------------------------------------------------------------- pieces

void testTape()
{
    Random random;
    for (int stereo = 0; stereo < 2; ++stereo)
    {
        std::vector<int16_t> data(Tape::wordsNeeded(4096));
        Tape t;
        t.data = data.data();
        t.words = 4096;
        t.stereo = stereo != 0;
        float l[kBlock], r[kBlock];
        for (int b = 0; b < 200; ++b)
        {
            for (int k = 0; k < kBlock; ++k)
            {
                l[k] = random.centred() * 0.9f;
                r[k] = random.centred() * 0.9f;
            }
            t.write(l, r, kClean, 1.0f, 1.0f, true);
        }
        double worst = 0;
        int still[2][2] = {}; // runs at the recorded speed, by direction and by whether the sides mix
        for (int i = 0; i < 2000; ++i)
        {
            alignas(16) float e[kBlock + kPad] = {}, al[kBlock + kPad] = {}, ar[kBlock + kPad] = {}, bl[kBlock + kPad] = {}, br[kBlock + kPad] = {};
            Run x;
            x.frames = 1 + static_cast<int>(random.word() >> 27);
            for (int k = 0; k < x.frames; ++k)
                e[k] = random.unit();
            x.position = static_cast<int>(random.unit() * static_cast<float>(t.capacity() - 1));
            x.phase = random.word() >> 16;
            x.step = static_cast<int32_t>(random.centred() * 4.0f * 65536.0f);
            x.envelope = e;
            x.ll = random.unit();
            x.lr = random.unit();
            x.rl = random.unit();
            x.rr = random.unit();
            if (! stereo)
                x.lr = x.rr = 0.0f;
            // The recorded speed has a way of its own, and so has a stereo tape whose sides stay apart.
            const bool backwards = (i & 4) != 0, apart = stereo && (i & 8);
            if (apart)
                x.lr = x.rl = 0.0f;
            if (i & 1)
            {
                x.step = backwards ? -65536 : 65536;
                ++still[backwards][apart];
            }
            if ((i & 48) == 0) // around the end of the ring
                x.position = (t.capacity() - 40 + static_cast<int>(random.word() >> 26)) % t.capacity();
            x.outL = al;
            x.outR = ar;
            play(t, x);
            x.outL = bl;
            x.outR = br;
            playPlain(t, x);
            for (int k = 0; k < x.frames; ++k)
                worst = std::max({worst, static_cast<double>(std::fabs(al[k] - bl[k])), static_cast<double>(std::fabs(ar[k] - br[k]))});
        }
        check(worst < 6e-4, f("the fast tape reader agrees with the plain one (stereo %.0f): off by %.6f", stereo, worst));
        check(still[0][0] > 100 && still[1][0] > 100 && (! stereo || (still[0][1] > 100 && still[1][1] > 100)), "at the recorded speed too");
    }
}

// The slower rings hold the same sound at the same places: whatever the speed, a run starts and ends where it should.
void testRings()
{
    for (int stereo = 0; stereo < 2; ++stereo)
        for (int rebuilt = 0; rebuilt < 2; ++rebuilt)
        {
            std::vector<int16_t> data(Tape::wordsNeeded(32768));
            Tape t;
            t.data = data.data();
            t.words = 32768;
            t.stereo = stereo != 0;
            const double w = 2.0 * 3.14159265358979 * 100.0 / 44100.0;
            float x[kBlock];
            int n = 0;
            for (int b = 0; b < 2000; ++b)
            {
                for (float& v : x)
                    v = static_cast<float>(0.5 * std::sin(w * n++));
                t.write(x, x, kClean, 1.0f, 1.0f, true);
            }
            if (rebuilt)
            {
                for (int k = Tape::offsetOf(t.words, 1); k < Tape::offsetOf(t.words, Tape::kRates); ++k)
                    data[static_cast<size_t>(k)] = 0;
                const int head = t.head;
                t.rebuild();
                t.head = head;
            }
            double worst = 0.0;
            for (const float ratio : {1.0f, 1.59f, 1.61f, 2.0f, 3.1f, 3.3f, 5.0f, 6.5f, 11.0f, -1.0f, -1.7f, -3.5f, -8.0f})
                for (int delay = 3000; delay < 3064; delay += 7)
                {
                    alignas(16) float e[kBlock + kPad] = {}, l[kBlock + kPad] = {}, r[kBlock + kPad] = {};
                    std::fill(e, e + kBlock, 1.0f);
                    Run run;
                    placeOf(t, 0, delay + 0.25, run.position, run.phase);
                    run.step = stepOf(ratio);
                    run.envelope = e;
                    run.ll = run.rr = 1.0f;
                    run.lr = run.rl = 0.0f;
                    run.outL = l;
                    run.outR = r;
                    run.frames = kBlock;
                    play(t, run);
                    for (int k = 0; k < kBlock; ++k)
                    {
                        const double at = n - 1 - (delay + 0.25) + static_cast<double>(run.step) / 65536.0 * k; // counted from the newest frame
                        worst = std::max(worst, std::fabs(l[k] - 0.5 * std::sin(w * at)));
                    }
                }
            check(worst < 1.5e-3, f("the slower rings keep time (stereo %.0f, rebuilt %.0f)", stereo, rebuilt) + f(": off by %.5f", worst));
        }
}

// While nobody plays fast, the slower rings may be left out. What they lack is then read from the full one, and never sounds
// old or wrong.
void testRingsLate()
{
    std::vector<int16_t> data(Tape::wordsNeeded(8192));
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = i & 1 ? 20000 : -20000; // what a reader must not find
    Tape t;
    t.data = data.data();
    t.words = 8192;
    t.stereo = false;
    const double w = 2.0 * 3.14159265358979 * 100.0 / 44100.0;
    float x[kBlock];
    int n = 0;
    double worst = 0.0;
    for (int b = 0; b < 700; ++b)
    {
        for (float& v : x)
            v = static_cast<float>(0.5 * std::sin(w * n++));
        t.write(x, x, kClean, 1.0f, 1.0f, true, b >= 400);
        if (b < 390)
            continue;
        for (const float ratio : {1.7f, 3.3f, 6.5f, -1.7f, -8.0f})
            for (const int extra : {12, 70, 200, 900, 3000})
            {
                const int delay = extra + static_cast<int>(std::max(ratio, 0.0f) * kBlock);
                alignas(16) float e[kBlock + kPad] = {}, l[kBlock + kPad] = {}, r[kBlock + kPad] = {};
                std::fill(e, e + kBlock, 1.0f);
                Run run;
                placeOf(t, 0, delay + 0.25, run.position, run.phase);
                run.step = stepOf(ratio);
                run.envelope = e;
                run.ll = run.rl = 1.0f;
                run.lr = run.rr = 0.0f;
                run.outL = l;
                run.outR = r;
                run.frames = kBlock;
                play(t, run);
                for (int k = 0; k < kBlock; ++k)
                    worst = std::max(worst, std::fabs(l[k] - 0.5 * std::sin(w * (n - 1 - (delay + 0.25) + run.step / 65536.0 * k))));
            }
    }
    check(worst < 1.5e-3, f("slower rings that start late are only read where they hold sound: off by %.5f", worst));
}

void testSpectralRoundTrip()
{
    std::vector<float> memory(Spectral::floatsNeeded() + 16);
    std::unique_ptr<Spectral> s(new Spectral);
    s->init(memory.data());
    const Stereo in = music(1.2);
    Stereo out(in.l.size());
    // Settings that change nothing: newest texture, no warp, no shift, no quantisation, no scattered phases.
    const Spectral::Settings x = {0.0f, 0.5f, 0.0f, 0.4951f, 0.5f, false, false, true};
    for (size_t i = 0; i + kBlock <= in.l.size(); i += kBlock)
        s->process(&in.l[i], &in.r[i], x, &out.l[i], &out.r[i]);
    double error = 0, power = 0;
    for (size_t i = 12000; i < in.l.size() - 64; ++i)
    {
        const double d = out.l[i] - in.l[i - Spectral::kDelay];
        error += d * d;
        power += static_cast<double>(in.l[i - Spectral::kDelay]) * in.l[i - Spectral::kDelay];
    }
    const double db = 10.0 * std::log10(error / power);
    check(db < -20.0, f("the spectral mode puts the sound together again: error %.1f dB", db));
}

void testReverb()
{
    std::vector<float> memory(Reverb::floatsNeeded(44100.0f) + 16);
    Reverb v;
    v.init(44100.0f, memory.data());
    alignas(16) float in[kBlock] = {}, l[kBlock], r[kBlock], none[kBlock] = {};
    in[0] = 1.0f;
    double early = 0, late = 0, sides = 0;
    float most = 0;
    for (int b = 0; b < 4 * 1378; ++b)
    {
        v.process(b == 0 ? in : none, none, 0.2f, 0.6f, 0.6f, l, r);
        for (int k = 0; k < kBlock; ++k)
        {
            (b < 1378 ? early : late) += static_cast<double>(l[k]) * l[k];
            sides += static_cast<double>(l[k] - r[k]) * (l[k] - r[k]);
            most = std::max(most, std::fabs(l[k]));
        }
    }
    check(early > 1e-6 && late < early * 0.05, f("the reverb rings and dies away: %.3g then %.3g", early, late));
    check(sides > early * 0.3, "the reverb's sides differ");
    // Silent long enough it costs nothing, also with REVERB up.
    for (int b = 0; b < 12 * 1378 && ! v.sleeping(); ++b)
        v.process(none, none, 0.2f, 0.6f, 0.6f, l, r);
    l[0] = r[kBlock - 1] = 1.0f;
    v.process(none, none, 0.2f, 0.6f, 0.6f, l, r);
    check(v.sleeping() && peakOfBlock(l, r) == 0.0f, "then the reverb sleeps");
    check(most < 0.5f, f("the reverb stays in bounds: %.3f", most));
}

// ---------------------------------------------------------------- the whole engine

void testDry()
{
    const Stereo in = music(1.0);
    for (int mode = 0; mode < kModes; ++mode)
    {
        Controls c;
        c.mode = mode;
        c.mix = 0.0f;
        c.feedback = 0.4f;
        c.character = mode % kCharacters;
        Rig a(c);
        const Stereo out = run(*a, in, {64});
        check(out.l == in.l && out.r == in.r, std::string("MIX 0 leaves the sound untouched in ") + kModeNames[mode]);
    }
}

void testSplits()
{
    const Stereo in = music(2.5);
    for (int mode = 0; mode < kModes; ++mode)
        for (int variant = 0; variant < 3; ++variant)
        {
            if (! mine())
                continue;
            Controls c;
            c.mode = mode;
            c.character = (mode + variant) % kCharacters;
            c.timeRnd = 0.6f;
            c.sizeRnd = variant == 2 ? -0.7f : 0.4f;
            c.pitchRnd = 0.3f;
            c.feedback = 0.5f;
            c.reverb = 0.4f;
            c.pitch = 3.0f;
            c.trigger = variant;
            c.modShape = kModSine + variant * 2;
            c.toTime = variant == 1;
            c.toDensity = 0.3f;
            c.mono = variant == 1;
            c.length = kSeconds1;
            auto act = [&](Engine& e) {
                return [&e, song = Engine::Song{0.0, 2.0 / kRate, true}](size_t i) mutable {
                    song.beat = static_cast<double>(i) * 2.0 / kRate;
                    e.song(song);
                    if (i == 22050)
                        e.noteOn(63, 0.8f);
                    if (i == 44100)
                        e.controls.freeze = true;
                    if (i == 66150)
                        e.noteOff(63);
                    if (i == 88200)
                        e.controls.freeze = false;
                };
            };
            Rig a(c), b(c), d(c);
            const Stereo x = run(*a, in, {64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 34}, act(*a)); // 738 = 22050 / 29.9
            const Stereo y = run(*b, in, {1}, act(*b));
            float worst = 0;
            // Events fall on different frames unless both cuts reach them: compare up to the first, and a run without.
            for (size_t i = 0; i < 22000; ++i)
                worst = std::max({worst, std::fabs(x.l[i] - y.l[i]), std::fabs(x.r[i] - y.r[i])});
            check(worst <= 2e-6f, f("block sizes make no difference before the events, mode %.0f variant %.0f: %.8f", mode, variant, worst));
            // The same events at the same frames with other cuts in between
            std::vector<int> odd;
            for (int left = 22050; left > 0;)
            {
                const int n = std::min(left, 1 + (left * 7) % 64);
                odd.push_back(n);
                left -= n;
            }
            const Stereo z = run(*d, in, odd, act(*d));
            worst = 0;
            for (size_t i = 0; i < z.l.size(); ++i)
                worst = std::max({worst, std::fabs(z.l[i] - y.l[i]), std::fabs(z.r[i] - y.r[i])});
            check(worst <= 2e-6f, f("block sizes make no difference with events, mode %.0f variant %.0f: %.8f", mode, variant, worst));
        }
}

void testInPlace()
{
    const Stereo in = music(1.0);
    Controls c;
    c.reverb = 0.5f;
    c.triggerOut = true;
    Rig a(c), b(c);
    const Stereo x = run(*a, in, {64}), y = run(*b, in, {64}, {}, true);
    check(x.l == y.l && x.r == y.r, "one buffer for input and output gives the same sound");
}

void testModesSound()
{
    const Stereo in = music(6.0);
    for (int mode = 0; mode < kModes; ++mode)
    {
        Controls c;
        c.mode = mode;
        c.mix = 1.0f;
        Rig a(c);
        const Stereo out = run(*a, in, {64});
        const float dry = rms(in.l, 88200, in.l.size()), wet = rms(out.l, 88200, out.l.size());
        check(finite(out), std::string("finite: ") + kModeNames[mode]);
        const double db = 20.0 * std::log10(static_cast<double>(wet / dry));
        std::printf("      %-9s wet against dry %+.1f dB, peak %.2f\n", kModeNames[mode], db, static_cast<double>(peak(out.l, 88200, out.l.size())));
        check(db > -9.0 && db < 6.0, std::string("a sensible level: ") + kModeNames[mode]);
    }
}

void testDelayTime()
{
    // One click; TIME at 0 plays the base time, DENSITY sets it.
    Stereo in(static_cast<size_t>(kRate * 3));
    in.l[1000] = in.r[1000] = 0.8f;
    Controls c;
    c.mode = kDelay;
    c.mix = 1.0f;
    c.trigger = kClock;
    c.density = 0.5f; // one tick
    c.division = 1.0f;
    c.time = 0.0f;
    c.shape = 0.0f;
    c.length = kSeconds4;
    Rig a(c);
    a->song({0.0, 2.0 / kRate, true});
    // Wait for the clock to be known: the click comes in the third second.
    std::fill(in.l.begin(), in.l.end(), 0.0f);
    std::fill(in.r.begin(), in.r.end(), 0.0f);
    in.l[90000] = in.r[90000] = 0.8f;
    const Stereo out = run(*a, in, {64});
    size_t at = 0;
    float most = 0;
    for (size_t i = 0; i < out.l.size(); ++i)
        if (std::fabs(out.l[i]) > most)
        {
            most = std::fabs(out.l[i]);
            at = i;
        }
    check(most > 0.05f && std::llabs(static_cast<long long>(at) - (90000 + 22050)) <= 2,
          f("an echo one beat long comes one beat later: %.0f frames, level %.2f", static_cast<double>(at) - 90000.0, most));

    // LOOP: TIME is the delay itself.
    c = Controls();
    c.mode = kLoop;
    c.mix = 1.0f;
    c.time = 0.25f;
    c.density = 0.0f;
    c.shape = 0.5f;
    c.length = kSeconds1;
    Rig b(c);
    Stereo again(static_cast<size_t>(kRate * 3));
    again.l[88200] = again.r[88200] = 0.8f;
    const Stereo loop = run(*b, again, {64});
    most = 0;
    for (size_t i = 0; i < loop.l.size(); ++i)
        if (std::fabs(loop.l[i]) > most)
        {
            most = std::fabs(loop.l[i]);
            at = i;
        }
    check(most > 0.1f && std::llabs(static_cast<long long>(at) - (88200 + 11000)) < 80,
          f("the looping delay echoes after a quarter of its buffer: %.0f frames, level %.2f", static_cast<double>(at) - 88200.0, most));
}

void testFreeze()
{
    Stereo in = music(6.0);
    for (size_t i = 3 * 44100; i < in.l.size(); ++i)
        in.l[i] = in.r[i] = 0.0f;
    for (int mode = 0; mode < kModes; ++mode)
    {
        Controls c;
        c.mode = mode;
        c.mix = 1.0f;
        c.density = 0.85f;
        c.length = kSeconds2;
        Rig a(c), b(c);
        const Stereo held = run(*a, in, {64}, [&](size_t i) { a->controls.freeze = i >= 2 * 44100; });
        const Stereo gone = run(*b, in, {64});
        const float x = rms(held.l, 4 * 44100, held.l.size()), y = rms(gone.l, 5 * 44100 + 22050, gone.l.size());
        check(x > 0.01f, std::string("FREEZE keeps sounding after the input has stopped: ") + kModeNames[mode] + f(" %.4f", x));
        check(y < 0.002f, std::string("without FREEZE it falls silent: ") + kModeNames[mode] + f(" %.5f", y));
    }
}

void testRecordings()
{
    const Stereo in = music(3.0);
    for (int mode : {static_cast<int>(kSwarm), static_cast<int>(kSpectral)})
    {
        Controls c;
        c.mode = mode;
        c.mix = 1.0f;
        c.length = kSeconds2;
        Rig a(c);
        run(*a, in, {64}, [&](size_t i) { a->controls.freeze = i >= 2 * 44100; });
        Recording kept;
        check(a->capture(kept) && ! kept.empty(), std::string("a recording can be kept: ") + kModeNames[mode]);
        Controls d = c;
        d.freeze = true;
        Rig b(d);
        check(b->recall(kept), "and put back");
        const Stereo silence(44100 * 2);
        const Stereo out = run(*b, silence, {64});
        check(rms(out.l, 22050, out.l.size()) > 0.01f, std::string("and heard again: ") + kModeNames[mode] + f(" %.4f", rms(out.l, 22050, out.l.size())));
        Recording again;
        check(b->capture(again), "kept a second time");
        if (mode == kSpectral)
            check(again.textures == kept.textures, "the textures come back exactly");
        check(again.audio == kept.audio && again.frames == kept.frames,
                  f("the tape comes back exactly: %.0f and %.0f frames", kept.frames, again.frames));
    }
}

// How many cents the strongest pitch is away from the one asked for.
double centsOff(const Buffer& x, size_t from, size_t to, double hertz)
{
    return 5.0 * measure::strongest(x, from, to, hertz, 5.0, -100, 100);
}

// A sine comes back at its own pitch times PITCH. DELAY and LOOP while they record shift with two heads, as the first
// module does, and only reach multiples of the window's rate: those are not held to a figure here.
void testPitch()
{
    struct Case
    {
        int mode;
        bool frozen;
        float size, density;
        double most, lowest; // cents, and the lowest pitch that the mode's windows can hold
    };
    const Case cases[] = {{kGrain, false, 0.8f, 0.75f, 15, 0}, {kSwarm, false, 0.8f, 0.8f, 40, 0}, {kStretch, false, 0.2f, 0.0f, 25, 300}, {kStretch, false, 0.5f, 0.0f, 10, 0},
                          {kStretch, false, 0.8f, 0.0f, 10, 0}, {kStretch, true, 0.5f, 0.0f, 10, 0}, {kLoop, true, 0.8f, 0.0f, 25, 0}, {kSpectral, false, 0.5f, 0.5f, 10, 0}, {kSpectral, true, 0.5f, 0.5f, 10, 0}};
    for (const Case& t : cases)
        for (const double hertz : {146.8, 329.6, 659.3})
            for (const float pitch : {-5.0f, 0.0f, 1.0f, 7.0f})
            {
                if (hertz < t.lowest || ! mine())
                    continue;
                auto e = std::make_unique<Engine>();
                Controls& c = e->controls;
                c.mode = t.mode;
                c.time = 0.2f;
                c.size = t.size;
                c.shape = 0.5f;
                c.density = t.density;
                c.pitch = pitch;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                e->init(static_cast<float>(kRate));
                Buffer out;
                for (int b = 0; b < 2600; ++b)
                {
                    float x[kBlock], l[kBlock], r[kBlock];
                    for (int k = 0; k < kBlock; ++k)
                        x[k] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * hertz * (b * kBlock + k) / kRate));
                    c.freeze = t.frozen && b >= 1700;
                    e->process(x, x, l, r, kBlock);
                    if (b >= 2100)
                        out.insert(out.end(), l, l + kBlock);
                }
                const double off = centsOff(out, 0, out.size(), hertz * std::pow(2.0, pitch / 12.0));
                check(std::fabs(off) <= t.most && rms(out, 0, out.size()) > 0.05f,
                      f("the pitch is right in mode %.0f at %.0f Hz", t.mode, hertz) + f(", size %.1f, pitch %.0f: %.0f cents off", t.size, pitch, off));
            }
}

// What was found wrong once.
void testRecordingsSurvive()
{
    const Stereo in = music(10.0);
    // The controls may move on while a recording is frozen.
    Controls c;
    c.character = kWornTape; // 16 seconds
    c.mix = 1.0f;
    Rig a(c);
    run(*a, in, {64}, [&](size_t i) {
        a->controls.freeze = i >= 9 * 44100;
        if (i >= 9 * 44100 + 4410)
        {
            a->controls.character = kClean; // 4 seconds
            a->controls.mode = kSpectral;
        }
    });
    Recording kept;
    check(a->capture(kept) && kept.frames > 8 * 44100, f("all of it is kept: %.0f frames", kept.frames));
    check(! kept.textures.empty() && kept.character == kWornTape, "with its textures and its own character");
    c.character = kClean;
    c.freeze = true;
    Rig b(c);
    check(b->recall(kept), "it can be put back");
    Rig never(Controls{});
    check(never->recall(kept), "or taken back before that");
    never->cancelRecall();
    run(*never, Stereo(4410), {64});
    check(! never->frozen(), "and then it never arrives");
    Recording waiting, again;
    check(b->capture(waiting) && waiting.audio == kept.audio && waiting.textures == kept.textures, "one that waits can be kept");
    const Stereo silence(44100);
    run(*b, silence, {64});
    check(b->capture(again) && again.audio == kept.audio && again.frames == kept.frames, f("all of it is back: %.0f frames", again.frames));
    // Two resets in a row, and a third within a block.
    b->reset();
    b->reset();
    run(*b, Stereo(40), {20});
    b->reset();
    run(*b, silence, {64});
    check(b->capture(again) && again.audio == kept.audio, f("resets leave it alone: %.0f frames", again.frames));
    b->controls.mode = kSwarm;
    const Stereo out = run(*b, silence, {64});
    check(rms(out.l, 22050, 44100) > 0.01f, "another mode plays it");
}

void testBrokenInput()
{
    for (int mode = 0; mode < kModes; ++mode)
        for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f})
        {
            Controls c;
            c.mode = mode;
            c.reverb = 0.5f;
            c.feedback = 0.6f;
            c.autoGain = true;
            c.length = kSeconds1;
            Rig a(c);
            Stereo in = music(4.0);
            in.l[30000] = in.r[50001] = bad;
            const Stereo out = run(*a, in, {64});
            bool fine = true;
            for (size_t i = 0; i < out.l.size(); ++i)
                if (i != 30000 && i != 50001)
                    fine = fine && std::isfinite(out.l[i]) && std::isfinite(out.r[i]) && std::fabs(out.l[i]) < 100.0f;
            check(fine && rms(out.l, 150000, out.l.size()) > 0.005f, std::string("one broken number does no harm: ") + kModeNames[mode] + f(" %g", bad));
        }
}

void testByHand()
{
    // With the clock, SEED and notes start something at once.
    for (int mode : {static_cast<int>(kGrain), static_cast<int>(kSwarm), static_cast<int>(kStretch), static_cast<int>(kSpectral)})
        for (float density : {0.1f, 0.5f, 0.7f})
        {
            Controls c;
            c.mode = mode;
            c.trigger = kClock;
            c.division = 64.0f;
            c.density = mode == kSwarm ? 0.5f : density;
            c.length = kSeconds2;
            Rig a(c);
            run(*a, music(1.0), {64});
            const uint32_t before = a->view().starts.load();
            a->seed(true);
            run(*a, music(0.01), {64});
            check(a->view().starts.load() > before, std::string("SEED acts between the ticks: ") + kModeNames[mode] + f(", density %.1f", density));
            a->seed(false);
        }
    {
        Controls c;
        c.density = 0.5f; // no grains by itself
        Rig a(c);
        run(*a, music(1.0), {64});
        const uint32_t before = a->view().starts.load();
        a->seed(true);
        a->seed(false);
        run(*a, music(0.5), {64});
        check(a->view().starts.load() == before + 1, "SEED plays one grain where DENSITY gives none");
    }
    {
        Controls c;
        c.mode = kSwarm;
        c.density = 0.9f;
        Rig a(c);
        run(*a, music(2.0), {64});
        check(a->view().starts.load() > 20, "SWARM reports its grains");
    }
    // One tick is enough to reach the next spectrum.
    {
        Controls c;
        c.mode = kSpectral;
        c.mix = 1.0f;
        c.density = 0.5f;
        c.trigger = kClock;
        c.division = 0.25f;
        const Stereo in = music(4.0);
        Rig a(c);
        const Stereo x = run(*a, in, {64});
        c.division = 1000.0f;
        Rig b(c);
        const Stereo y = run(*b, in, {64});
        // Each tick bends one spectrum: in most stretches of a sixteenth there is a difference.
        int differ = 0;
        for (size_t s = 8; s < 32; ++s)
        {
            float most = 0.0f;
            for (size_t i = s * 5512; i < (s + 1) * 5512; ++i)
                most = std::max(most, std::fabs(x.l[i] - y.l[i]));
            differ += most > 0.02f;
        }
        check(differ > 18, f("ticks reach the spectrum: %.0f of 24", differ));
    }
}

void testFrozenFromTheStart()
{
    const Stereo in = music(3.0);
    for (int mode = 0; mode < kModes; ++mode)
        for (const Route route : {kRouteTrack, kRouteInstrument})
        {
            Controls c;
            c.mode = mode;
            c.mix = 1.0f;
            c.density = 0.85f;
            c.source = route == kRouteTrack ? kAudio : kAuto;
            c.freeze = true;
            Rig a(c);
            a->route(route);
            a->reset();
            const Stereo out = run(*a, in, {64}, [&](size_t i) {
                if (i / 64 == 300)
                    a->noteOn(60, 1.0f);
                if (i / 64 == 400)
                    a->noteOff(60);
                a->controls.freeze = i < 44100;
            });
            Recording kept;
            check(finite(out) && a->capture(kept) && kept.frames > 44100, std::string("FREEZE before anything was recorded: ") + kModeNames[mode] + f(", %.0f frames later", kept.frames));
        }
}

// Players add whole groups of four frames, so what is behind the last frame must be a number too.
void testPadding()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (float hertz : {5.0f, 100.0f, 170.0f, 180.0f, 3000.0f})
        for (int n = 1; n <= kBlock; ++n)
        {
            alignas(16) float x[kBlock + kPad];
            std::fill(x, x + kBlock + kPad, nan);
            WaveReader r;
            r.place(3, 0.4f);
            r.start(0.1f, hertz / static_cast<float>(kRate));
            r.render(x, n, hertz / static_cast<float>(kRate));
            bool fine = true;
            for (int k = 0; k < ((n + 3) & ~3); ++k)
                fine = fine && std::isfinite(x[k]);
            check(fine, f("a wave of %.0f Hz writes whole groups, %.0f frames", hertz, n));
        }
}

void testLongClock()
{
    for (int length : {static_cast<int>(kSeconds4), static_cast<int>(kSeconds16)})
    {
        Controls c;
        c.mode = kDelay;
        c.trigger = kClock;
        c.division = 16.0f; // eight seconds
        c.density = 0.5f;
        c.time = 0.0f;
        c.shape = 0.0f;
        c.mix = 1.0f;
        c.length = length;
        Rig a(c);
        const size_t click = 20 * 44100;
        Stereo in(30 * 44100);
        for (size_t i = 0; i < 400; ++i)
            in.l[click + i] = in.r[click + i] = 0.5f * static_cast<float>(std::sin(0.1 * static_cast<double>(i)));
        const Stereo out = run(*a, in, {64});
        size_t at = 0;
        for (size_t i = click + 2000; i < out.l.size(); ++i)
            if (std::fabs(out.l[i]) > 0.05f)
            {
                at = i - click;
                break;
            }
        const double seconds = static_cast<double>(at) / kRate, wanted = length == kSeconds4 ? 2.0 : 8.0;
        check(std::fabs(seconds - wanted) < 0.02, f("ticks 8 s apart give an echo after %.3f s, %.0f wanted", seconds, wanted));
    }
}

void testHeldWaves()
{
    const Stereo in(44100 * 3);
    Controls c;
    c.source = kWavesOnly;
    c.bank = 0;
    c.time = 0.0f;
    c.density = 0.9f;
    c.shape = 0.6f;
    c.mix = 1.0f;
    c.pitch = -12.0f;
    // By itself, on an effect's track
    Rig a(c);
    a->route(kRouteTrack);
    a->reset();
    run(*a, in, {64});
    a->controls.freeze = true;
    Stereo out = run(*a, Stereo(44100), {64});
    const float first = rms(out.l, 11025, 22050), last = rms(out.l, 33075, 44100);
    check(first > 0.02f && std::fabs(last / first - 1.0f) < 0.4f, f("FREEZE holds the grains of the waves: %.3f then %.3f", first, last));
    uint32_t before = a->view().starts.load();
    a->seed(true);
    a->seed(false);
    run(*a, Stereo(44100), {64});
    check(a->view().starts.load() == before + 1, f("one SEED adds one grain, not %.0f", a->view().starts.load() - before));
    a->seed(true);
    out = run(*a, Stereo(44100), {64});
    a->seed(false);
    float jump = 0.0f;
    for (size_t i = 1; i < out.l.size(); ++i)
        jump = std::max(jump, std::fabs(out.l[i] - out.l[i - 1]));
    check(a->view().starts.load() > before + 20 && jump < 0.06f, f("new grains take the place of held ones without a click: %.4f", jump));
    // From a key that is still down: it is held too, and the next note plays from what was recorded.
    c.source = kAuto;
    Rig b(c);
    b->route(kRouteInstrument);
    b->reset();
    b->noteOn(60, 1.0f);
    run(*b, in, {64});
    b->controls.freeze = true;
    run(*b, Stereo(640), {64});
    before = b->view().starts.load();
    run(*b, Stereo(44100), {64});
    check(b->view().starts.load() == before, "nothing new starts while the grains of a key are held");
    b->noteOn(64, 1.0f);
    run(*b, Stereo(22050), {64});
    check(b->view().starts.load() > before + 5, "until the next note");
}

void testWaves()
{
    const Stereo in(44100 * 3);
    Controls c;
    c.source = kAuto;
    c.mix = 0.6f;
    c.density = 0.3f;
    Rig a(c);
    a->route(kRouteInstrument);
    a->reset();
    const Stereo out = run(*a, in, {64}, [&](size_t i) {
        if (i / 64 == 44100 / 64)
            a->noteOn(60, 1.0f);
        if (i / 64 == 88200 / 64)
            a->noteOff(60);
    });
    check(rms(out.l, 0, 44000) < 1e-5f, "without an input the waves wait for a note");
    check(rms(out.l, 50000, 88000) > 0.02f, f("and play while it is held: %.4f", rms(out.l, 50000, 88000)));
    // Pitch: only the voice, one octave above its root.
    c.mix = 0.0f;
    c.bank = 0;
    Rig b(c);
    b->route(kRouteInstrument);
    b->reset();
    const Stereo tone = run(*b, in, {64}, [&](size_t i) {
        if (i / 64 == 0)
            b->noteOn(60, 1.0f);
    });
    // Autocorrelation around the expected period
    const double expected = kRate / 261.62;
    double best = -1;
    int lag = 0;
    for (int d = 60; d < 400; ++d)
    {
        double s = 0;
        for (size_t i = 60000; i < 80000; ++i)
            s += static_cast<double>(tone.l[i]) * tone.l[i + static_cast<size_t>(d)];
        if (s > best * 1.0001)
        {
            best = s;
            lag = d;
        }
    }
    const double cycles = lag / expected;
    check(best > 0.1 && std::fabs(cycles - std::round(cycles)) < 0.02 && cycles > 0.9,
          f("key 60 of the waves is 261.6 Hz: period %.0f frames, %.3f expected", lag, expected));
}

// After a reset, the sound must be that of a new engine, bit for bit: nothing of what went before is left anywhere,
// although a reset does not wipe all of its memory at once.
// A choke in the middle of an engine block leaves nothing that high feedback could build up again.
// After STOP the first hit comes back from the tape as it would have without it: its attack is not faded in or cut.
void testFirstEcho()
{
    for (int notes = 0; notes < 2; ++notes) // a drum in the input, or a note of the built-in waves
        for (int late : {0, 17, 40})
    {
        std::vector<float> out[2];
        for (int stopped = 0; stopped < 2; ++stopped)
        {
            Controls c;
            c.mode = kDelay;
            c.density = 0.3f;
            c.time = 0.0f;
            c.shape = 0.0f; // no tremolo: that starts again with a stop
            c.source = notes ? kWavesOnly : kAudio;
            c.mix = 1.0f;
            c.reverb = 0.0f;
            Rig e(c);
            const int before = 44160;
            std::vector<float> in(static_cast<size_t>(before * 2 + 44160), 0.0f);
            if (stopped && ! notes)
                for (int i = 0; i < before / 2; ++i)
                    in[static_cast<size_t>(i)] = 0.5f * std::sin(0.05f * static_cast<float>(i));
            for (int i = 0; i < 4000; ++i) // a drum
                in[static_cast<size_t>(before * 2 + late + i)] =
                    0.8f * std::cos(0.03f * static_cast<float>(i)) * std::exp(-0.001f * static_cast<float>(i));
            if (notes)
            {
                std::fill(in.begin(), in.end(), 0.0f);
                e->route(kRouteInstrument);
            }
            for (size_t at = 0; at + 64 <= in.size(); at += 64)
            {
                if (stopped && notes && at == static_cast<size_t>(before / 2 / 64 * 64))
                    e->noteOn(60, 1.0f);
                if (stopped && at == static_cast<size_t>(before))
                    e->silence();
                if (notes && at == static_cast<size_t>(before * 2 + 64 * (late & 3)))
                    e->noteOn(60, 1.0f);
                float l[64], r[64];
                e->process(&in[at], &in[at], l, r, 64);
                if (at >= static_cast<size_t>(before * 2))
                    out[stopped].insert(out[stopped].end(), l, l + 64);
            }
        }
        float apart = 0.0f, loud = 0.0f;
        for (size_t i = 0; i < out[0].size(); ++i)
        {
            apart = std::max(apart, std::fabs(out[0][i] - out[1][i]));
            loud = std::max(loud, std::fabs(out[0][i]));
        }
        check(loud > 0.2f, "the hit comes back");
        const float least = notes ? 0.003f : 0.03f; // the limiter begins again with a stop, and settles for seconds
        check(apart < least, "the first echo after a stop is the same as any other");
        if (apart >= least)
            std::printf("      %s %d frames late: %.4f apart, of %.3f\n", notes ? "a note" : "a drum", late, static_cast<double>(apart), static_cast<double>(loud));
    }
}

void testChokeSilent()
{
    for (int mode = 0; mode < kModes; ++mode)
        for (int character = 0; character < kCharacters; ++character)
        {
            if (! mine())
                continue;
            float worst = 0.0f, before = 1.0f;
            for (int turn = 0; turn < 6; ++turn)
            {
                Controls c;
                c.mode = mode;
                c.character = character;
                c.density = 0.8f;
                c.size = 0.6f;
                c.time = 0.05f;
                c.mix = 1.0f;
                c.reverb = turn < 3 ? 0.0f : 0.5f;
                c.feedback = 0.8f;
                c.shape = turn % 3 == 0 ? 0.5f : turn % 3 == 1 ? 0.2f : 0.9f;
                Rig e(c);
                e->route(kRouteInstrument);
                e->noteOn(60, 0.8f);
                float x[64], none[64] = {}, l[64], r[64], loudest = 0.0f;
                int at = 0;
                const auto play = [&](int n)
                {
                    for (int k = 0; k < n; ++k, ++at)
                        x[k] = 0.7f * std::sin(6.2831853f * (turn % 3 == 2 || turn == 3 ? 700.0f : 60.0f) * static_cast<float>(at) / 44100.0f);
                    e->process(x, x, l, r, n);
                    for (int k = 0; k < n; ++k)
                        loudest = std::max(loudest, std::fabs(l[k]));
                };
                for (int i = 0; i < 700; ++i)
                    play(64);
                play(1 + turn * 6);
                e->silence();
                before = std::min(before, loudest);
                for (int i = 0; i < 1000; ++i)
                {
                    e->process(none, none, l, r, 64);
                    for (int k = 0; k < 64 && i > 1; ++k)
                        worst = std::max(worst, std::max(std::fabs(l[k]), std::fabs(r[k])));
                }
            }
            check(before > 0.05f && worst < 1e-5f, f("mode %.0f character %.0f: silent after a choke", mode, character) + f(": %.6f, %.6f before", worst, before));
        }
}

void testLikeNew()
{
    const Stereo loud = music(2.0), later = music(3.0);
    for (int mode = 0; mode < kModes; ++mode)
        for (int variant = 0; variant < 3; ++variant)
        {
            if (! mine())
                continue;
            Controls c;
            c.mode = mode;
            c.character = variant == 2 ? kWornTape : variant;
            c.reverb = 0.6f;
            c.feedback = 0.6f;
            c.density = 0.8f;
            c.shape = mode == kSpectral ? 0.4f : 0.9f; // above the middle, GRAIN and DELAY smear
            c.pitch = 7.0f;
            c.mix = 1.0f;
            c.length = kSeconds2;
            c.mono = variant == 1;
            Rig a(c), b(c);
            run(*a, loud, {64});
            a->reset();
            b->reset();
            const std::string name = f("mode %.0f variant %.0f", mode, variant);
            if (mode == kSpectral && variant == 0)
            {
                // Kept at once, there is nothing to keep.
                Recording left;
                a->capture(left);
                check(left.audio.empty() && std::count(left.textures.begin(), left.textures.end(), 0) == static_cast<long>(left.textures.size()),
                      name + ": a reset leaves nothing to save");
            }
            const Stereo x = run(*a, later, {64}), y = run(*b, later, {64});
            size_t at = 0;
            while (at < x.l.size() && x.l[at] == y.l[at] && x.r[at] == y.r[at])
                ++at;
            check(at == x.l.size() && peak(y.l, 0, y.l.size()) > 0.05f,
                  name + f(": after a reset it sounds like new, but frame %.0f of %.0f differs", static_cast<double>(at), static_cast<double>(x.l.size())));
            // Also what SPECTRAL would save
            Recording kept, same;
            a->controls.freeze = b->controls.freeze = true;
            run(*a, Stereo(4096), {64});
            run(*b, Stereo(4096), {64});
            check(a->capture(kept) == b->capture(same) && kept.audio == same.audio && kept.textures == same.textures, name + ": it saves the same");
        }

    // The same for a recording that is recalled: whatever sounded before, it goes on alike.
    for (int mode = 0; mode < kModes; ++mode)
    {
        if (! mine())
            continue;
        Controls c;
        c.mode = mode;
        c.density = 0.8f;
        c.mix = 1.0f;
        c.length = kSeconds2;
        Rig source(c);
        run(*source, music(2.5), {64});
        source->controls.freeze = true;
        run(*source, Stereo(8192), {64});
        Recording kept;
        check(source->capture(kept), "a recording to recall");
        Stereo heard[2];
        for (int i = 0; i < 2; ++i)
        {
            Rig e(c);
            Stereo in(66150);
            for (size_t k = 0; k < in.l.size(); ++k) // another sound each, far from the recording's
                in.l[k] = in.r[k] = i ? 0.0f : 0.5f * static_cast<float>(std::sin(2.0 * static_cast<double>(k)));
            run(*e, in, {64});
            e->controls.freeze = true;
            e->recall(kept);
            heard[i] = run(*e, Stereo(44100), {64});
        }
        // Grains start by chance, so this listens where only the other sound was, at 14 kHz. The first moments are the
        // fade between the two.
        double left[2] = {};
        for (int i = 0; i < 2; ++i)
            for (size_t k = 1000; k + 1000 < heard[i].l.size(); k += 1000)
                left[i] = std::max(left[i], measure::tone(heard[i].l, k, k + 1000, 2.0 * kRate / measure::kTwoPi, kRate));
        check(left[0] < left[1] * 2.0 + 1e-4 && peak(heard[1].l, 0, heard[1].l.size()) > 0.02f,
              f("nothing of the old sound stays when mode %.0f recalls: %.6f, without it %.6f", mode, left[0], left[1]));
    }

    // Two channels come back after one: the second must not play what it heard before.
    for (int mode = 0; mode < kModes; ++mode)
    {
        Controls c;
        c.mode = mode;
        c.density = 0.8f;
        c.mix = 1.0f;
        c.length = kSeconds2;
        Rig e(c);
        run(*e, music(2.0), {64});
        const Stereo silence(44100);
        e->controls.mono = true;
        run(*e, silence, {64});
        e->controls.mono = false;
        const Stereo out = run(*e, silence, {64});
        check(peak(out.l, 0, 44100) < 1e-3f && peak(out.r, 0, 44100) < 1e-3f, f("mode %.0f forgets on the way from one channel to two", mode));
    }
}

void testRest()
{
    Stereo in = music(8.0);
    for (size_t i = 44100; i < in.l.size(); ++i)
        in.l[i] = in.r[i] = 0.0f;
    Controls c;
    c.length = kSeconds1;
    c.reverb = 0.3f;
    Rig a(c);
    bool early = false;
    run(*a, in, {64}, [&](size_t i) { early |= i > 64 && i < 60000 && a->resting(); });
    check(! early, "it does not rest while something may still sound");
    check(a->resting(), "it rests once all is silent");
    a->controls.freeze = true;
    const Stereo more(6400);
    run(*a, more, {64});
    check(! a->resting(), "a frozen tape never rests");
}

// How much of the sound below 5 kHz lies at the partials of three notes, in per cent.
double inTune(const std::vector<float>& x, const double* notes, double ratio)
{
    const size_t n = x.size(); // a power of two
    std::vector<std::complex<double>> a(n);
    for (size_t i = 0; i < n; ++i)
    {
        size_t turned = 0;
        for (size_t b = 1, m = n >> 1; m > 0; b <<= 1, m >>= 1)
            turned |= (i & b) != 0 ? m : 0;
        a[turned] = x[i] * (0.5 - 0.5 * std::cos(6.283185307179586 * static_cast<double>(i) / static_cast<double>(n)));
    }
    for (size_t size = 2; size <= n; size <<= 1)
        for (size_t k = 0; k < size / 2; ++k)
        {
            const std::complex<double> w = std::polar(1.0, -6.283185307179586 * static_cast<double>(k) / static_cast<double>(size));
            for (size_t i = k; i < n; i += size)
            {
                const std::complex<double> u = a[i], v = a[i + size / 2] * w;
                a[i] = u + v;
                a[i + size / 2] = u - v;
            }
        }
    double right = 0.0, all = 0.0;
    for (size_t i = 30; static_cast<double>(i) * kRate / static_cast<double>(n) < 5000.0; ++i)
    {
        const double hz = static_cast<double>(i) * kRate / static_cast<double>(n), power = std::norm(a[i]);
        bool belongs = false;
        for (int k = 0; k < 18; ++k)
        {
            const double partial = notes[k / 6] * (k % 6 + 1) * ratio;
            belongs |= std::fabs(hz - partial) < std::max(3.0, partial * 0.0145);
        }
        all += power;
        right += belongs ? power : 0.0;
    }
    return 100.0 * right / all;
}

// A transposed chord in SPECTRAL, live and frozen. Partials that go their own ways smear over the keys between.
void testChord()
{
    for (const bool frozen : {false, true})
        for (const float pitch : {-12.0f, -5.0f, 3.0f, 7.0f})
        {
            if (! mine())
                continue;
            Controls c;
            c.mode = kSpectral;
            c.size = c.shape = c.density = 0.5f;
            c.pitch = pitch;
            c.mix = 1.0f;
            c.reverb = 0.0f;
            Rig e(c);
            const double notes[] = {130.81, 164.81, 196.0};
            std::vector<float> out;
            float x[64], l[64], r[64];
            for (int t = 0; out.size() < 65536; t += 64)
            {
                for (int k = 0; k < 64; ++k)
                {
                    double v = 0.0;
                    for (int p = 0; p < 18; ++p)
                        v += std::sin(6.283185307179586 * notes[p / 6] * (p % 6 + 1) * (t + k) / kRate + p % 6) / (p % 6 + 1);
                    x[k] = static_cast<float>(0.1 * v);
                }
                e->controls.freeze = frozen && t > 88200;
                e->process(x, x, l, r, 64);
                if (t > 132300)
                    out.insert(out.end(), l, l + 64);
            }
            const double right = inTune(out, notes, std::pow(2.0, pitch / 12.0));
            check(right > 90.0, f("a chord at PITCH %.0f, frozen %.0f", pitch, frozen) + f(": %.1f %% of it is in tune", right));
        }
}

// A tone in SPECTRAL is as loud transposed as it is untransposed.
void testEvenLevel()
{
    double plain = 0.0;
    for (const float pitch : {0.0f, -12.0f, -5.0f, 7.0f, 12.0f})
    {
        Controls c;
        c.mode = kSpectral;
        c.size = c.shape = c.density = 0.5f;
        c.pitch = pitch;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        Rig e(c);
        float x[64], l[64], r[64];
        double power = 0.0;
        for (int t = 0; t < 4 * 44100; t += 64)
        {
            for (int k = 0; k < 64; ++k)
                x[k] = 0.3f * std::sin(0.0332119f * static_cast<float>((t + k) % 189190)); // 233.1 Hz, whole periods
            e->process(x, x, l, r, 64);
            for (int k = 0; k < 64 && t > 88200; ++k)
                power += static_cast<double>(l[k]) * static_cast<double>(l[k]);
        }
        const double level = 10.0 * std::log10(power);
        if (pitch == 0.0f)
            plain = level;
        check(std::fabs(level - plain) < 2.0, f("the level holds at PITCH %.0f: %.1f dB apart", pitch, level - plain));
    }
}

// Many grains that play the same are not much louder than a few, so the limiter leaves the music its dynamics.
void testEvenGrains()
{
    for (int mode : {static_cast<int>(kGrain), static_cast<int>(kSwarm)})
    {
        double least = 100, most = -100;
        for (float size : {0.65f, 0.95f})
            for (float density : {0.0f, 0.1f, 0.2f, 0.8f, 0.9f, 1.0f})
            {
                Controls c;
                c.mode = mode;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.time = 0.2f;
                c.size = size;
                c.shape = 0.4f;
                c.density = density;
                Rig e(c);
                Stereo in(5 * 44100);
                for (size_t i = 0; i < in.l.size(); ++i)
                    in.l[i] = in.r[i] = 0.01f * static_cast<float>(std::sin(0.0156720 * static_cast<double>(i)) + std::sin(0.0394650 * static_cast<double>(i))) /* 110 and 277 Hz */;
                const Stereo out = run(*e, in, {64});
                const double level = 20 * std::log10(rms(out.l, 2 * 44100, out.l.size()) / 0.01);
                least = std::min(least, level);
                most = std::max(most, level);
            }
        check(most < 7.0 && most - least < 9.0, std::string(kModeNames[mode]) + f(": dense grains are %.1f to %.1f dB louder than the sound itself", least, most));
    }
}

// Plays `frames` of a sound that goes on, in blocks of 64.
Stereo playOn(Engine& e, const std::function<float(long)>& sound, long& at, int frames)
{
    Stereo in(static_cast<size_t>(frames));
    for (size_t i = 0; i < in.l.size(); ++i)
        in.l[i] = in.r[i] = sound(at++);
    return run(e, in, {64});
}
float biggestStep(const std::vector<float>& x)
{
    float most = 0.0f;
    for (size_t i = 1; i < x.size(); ++i)
        most = std::max(most, std::fabs(x[i] - x[i - 1]));
    return most;
}
double decibels(double x) { return 20 * std::log10(x + 1e-12); }
float hissing(long i)
{
    uint32_t h = static_cast<uint32_t>(i) * 2654435761u;
    h = (h ^ h >> 15) * 2246822519u;
    h ^= h >> 13;
    return 0.1f * (static_cast<float>(h >> 8) / 8388608.0f - 1.0f);
}
float lowTone(long i) { return 0.5f * static_cast<float>(std::sin(6.2831853 * 55 * static_cast<double>(i % 44100) / kRate)); }

// Grains whose TIME moves, or is a little random, are about as loud as those that all read the same place. And however long
// they are, FREEZE does not silence them.
void testGrainsKeepLevel()
{
    for (int mode : {static_cast<int>(kGrain), static_cast<int>(kSwarm)})
        for (float density : {0.1f, 0.9f})
        {
            const auto level = [&](int what) {
                Controls c;
                c.mode = mode;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.time = 0.2f;
                c.size = 0.95f;
                c.density = density;
                c.length = kSeconds2;
                if (what == 1)
                    c.timeRnd = 0.1f;
                Rig e(c);
                long at = 0;
                playOn(*e, hissing, at, 3 * 44100);
                if (what == 3)
                {
                    e->controls.freeze = true;
                    playOn(*e, hissing, at, 44100);
                }
                if (what != 2)
                    return decibels(rms(playOn(*e, hissing, at, 5 * 44100).l, 0, 5 * 44100));
                double sum = 0.0;
                for (int i = 0; i < 100; ++i)
                {
                    e->controls.time = 0.1f + 0.006f * static_cast<float>(i);
                    const double r = rms(playOn(*e, hissing, at, 2205).l, 0, 2205);
                    sum += r * r / 100;
                }
                return decibels(std::sqrt(sum));
            };
            const double still = level(0);
            static const char* const kWhat[] = {"", "a little random", "moving", "frozen"};
            for (int what = 1; what < 4; ++what)
            {
                const double other = level(what);
                check(other > still - 8.0 && other < still + 3.0,
                      std::string(kModeNames[mode]) + f(" density %.1f: %.1f dB, ", density, other) + kWhat[what] + f("; still %.1f", still));
            }
        }
}

// SPECTRAL is as loud after PITCH was turned as when it starts there, whatever the moment.
void testMovedSpectrum()
{
    const auto chord = [](long i) {
        double v = 0.0;
        for (double hz : {110.0, 164.8, 220.0, 277.2, 415.3, 622.3})
            v += std::sin(6.2831853 * hz * static_cast<double>(i) / kRate + hz);
        return 0.03f * static_cast<float>(v);
    };
    for (float pitch : {5.0f, 12.0f})
        for (int freeze = 0; freeze < 2; ++freeze)
        {
            double least = 100.0, most = -100.0;
            for (int moment = -1; moment < 4; ++moment)
            {
                Controls c;
                c.mode = kSpectral;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.size = c.shape = 0.5f;
                c.pitch = moment < 0 ? pitch : 0.0f;
                Rig e(c);
                long at = 0;
                playOn(*e, chord, at, 66150 + 333 * moment);
                e->controls.freeze = freeze;
                playOn(*e, chord, at, 22050);
                e->controls.pitch = pitch;
                playOn(*e, chord, at, 22050);
                const double level = decibels(rms(playOn(*e, chord, at, 44100).l, 0, 44100));
                least = std::min(least, level);
                most = std::max(most, level);
            }
            check(most - least < 1.0, f("SPECTRAL turned to %.0f semitones is %.1f to %.1f dB loud", pitch, least, most) + (freeze ? ", frozen" : ""));
        }
}

// SPECTRAL: SHAPE turned down leaves the loudest partials of a quiet sound too. DENSITY at 0 takes the sound in, slowly.
void testSpectrumNeverMute()
{
    const auto chord = [](long i) { return 0.01f * static_cast<float>(std::sin(0.0569917 * static_cast<double>(i)) + std::sin(0.0789 * static_cast<double>(i))); };
    for (float shape : {0.0f, 0.1f, 0.3f, 0.45f})
    {
        Controls c;
        c.mode = kSpectral;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.size = 0.5f;
        c.shape = shape;
        Rig e(c);
        long at = 0;
        playOn(*e, chord, at, 44100);
        const double level = decibels(rms(playOn(*e, chord, at, 44100).l, 0, 44100) / 0.01);
        check(level > -2.0 && level < 9.0, f("SPECTRAL shape %.2f: a quiet chord comes out at %.1f dB", shape, level));
    }
    Controls c;
    c.mode = kSpectral;
    c.mix = 1.0f;
    c.reverb = c.density = 0.0f;
    c.size = c.shape = 0.5f;
    Rig e(c);
    long at = 0;
    playOn(*e, hissing, at, 2 * 44100);
    double last = -100.0;
    for (int i = 0; i < 4; ++i)
    {
        const double level = decibels(rms(playOn(*e, hissing, at, 88200).l, 0, 88200) / 0.0577);
        check(level > -30.0 && level > last && level < last + (i ? 6.0 : 100.0), f("SPECTRAL density 0 after %.0f s: %.1f dB, %.1f before", 2 * i + 4, level, last));
        last = level;
    }
}

// Taps, seeds and jumps of DENSITY faster than a fade.
void testQuickMoves()
{
    for (int mode : {static_cast<int>(kDelay), static_cast<int>(kLoop)})
        for (int freeze = 0; freeze < 2; ++freeze)
            for (int gap : {60, 200, 800, 4410})
            {
                Controls c;
                c.mode = mode;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.trigger = kHand;
                c.density = 0.6f;
                c.size = 0.7f;
                c.time = mode == kDelay ? 0.0f : 0.1f;
                c.shape = 0.6f;
                c.length = kSeconds2;
                Rig e(c);
                long at = 0;
                playOn(*e, lowTone, at, 3 * 44100);
                e->controls.freeze = freeze;
                playOn(*e, lowTone, at, 4410);
                float worst = 0.0f;
                Random random;
                for (int i = 0; i < 30; ++i)
                {
                    e->seed(true);
                    worst = std::max(worst, biggestStep(playOn(*e, lowTone, at, gap / 2).l));
                    e->seed(false);
                    worst = std::max(worst, biggestStep(playOn(*e, lowTone, at, gap - gap / 2 + (i % 6 == 5 ? 9000 + static_cast<int>(random.unit() * 9000) : 0)).l));
                }
                check(worst < 0.035f, std::string(kModeNames[mode]) + (freeze ? " frozen" : "") + f(": seeds %.0f frames apart step by %.3f", gap, worst));
            }
    // TO DENSITY by a square: the diffusion that starts leaves no hole.
    for (int mode : {static_cast<int>(kStretch), static_cast<int>(kLoop)})
    {
        Controls c;
        c.mode = mode;
        c.mix = 1.0f;
        c.reverb = c.density = 0.0f;
        c.toDensity = 1.0f;
        c.modShape = kModSquare;
        c.modRate = 2.0f;
        c.time = 0.1f;
        c.size = 0.6f;
        Rig e(c);
        long at = 0;
        playOn(*e, hissing, at, 3 * 44100);
        const Stereo out = playOn(*e, hissing, at, 6 * 44100);
        double least = 100.0;
        for (size_t i = 0; i + 220 <= out.l.size(); i += 110)
            least = std::min<double>(least, rms(out.l, i, i + 220));
        const double hole = decibels(least / rms(out.l, 0, out.l.size()));
        check(hole > -21.0, std::string(kModeNames[mode]) + f(": DENSITY that jumps up leaves a hole of %.1f dB", hole));
    }
}

// The largest corner in a wave: what is left of it when everything smooth is taken out.
double corner(const std::vector<float>& x, size_t from = 0)
{
    double most = 0.0;
    for (size_t i = from; i + 4 < x.size(); ++i)
        most = std::max(most, std::fabs(static_cast<double>(x[i]) - 4.0 * x[i + 1] + 6.0 * x[i + 2] - 4.0 * x[i + 3] + x[i + 4]));
    return most;
}

// What a switch cuts off ends softly: no low thump under a bright sound, no corner in a low one.
void testSoftEnds()
{
    const auto bright = [](long i) { return static_cast<float>(0.4 * std::sin(6.283185307 * 5200 * static_cast<double>(i) / kRate) + 0.3 * std::sin(6.283185307 * 7900 * static_cast<double>(i) / kRate)); };
    const auto soft = [](long i) {
        double x = 0.0;
        for (const double hertz : {65.4, 98.0, 130.8})
            x += 0.05 * std::sin(6.283185307 * hertz * static_cast<double>(i) / kRate);
        return static_cast<float>(x);
    };
    for (int what = 0; what < 2; ++what)
        for (int mode = 0; mode < kModes; ++mode)
        {
            Controls c;
            c.mode = mode;
            c.mix = 1.0f;
            c.reverb = 0.0f;
            c.density = 0.8f;
            c.time = 0.1f;
            c.size = 0.6f;
            c.shape = 0.3f;
            c.length = kSeconds1;
            Rig e(c);
            long at = 0;
            playOn(*e, bright, at, 88200);
            double low[3] = {}, most = 0.0;
            for (int i = 0; i < 16; ++i)
            {
                if (what == 0)
                    e->controls.freeze = (i & 1) == 0;
                else if ((i & 1) == 0)
                    e->silence();
                for (const float x : playOn(*e, bright, at, 5000 + 7 * i).l)
                {
                    double y = x;
                    for (double& v : low)
                        y = v += 0.0819 * (y - v); // 600 Hz
                    most = std::max(most, std::fabs(y));
                }
            }
            check(decibels(most) < -20.0, std::string(kModeNames[mode]) + (what == 0 ? ": FREEZE" : ": a choke") + f(" thumps under a bright sound, %.1f dB", decibels(most)));
        }

    // FREEZE on and off, and the seams of what it repeats.
    for (float shape : {0.0f, 1.0f})
    {
        Controls c;
        c.mode = kDelay;
        c.mix = 1.0f;
        c.reverb = c.time = 0.0f;
        c.density = 0.8f;
        c.shape = shape;
        Rig e(c);
        long at = 0;
        playOn(*e, soft, at, 88200);
        double most = 0.0;
        for (int i = 0; i < 16; ++i)
        {
            e->controls.freeze = (i & 1) == 0;
            most = std::max(most, corner(playOn(*e, soft, at, 11025).l));
        }
        check(most < 0.004, f("delay, SHAPE %.0f: FREEZE leaves a corner of %.4f", shape, most));
    }

    // Grains that FREEZE left close to the record head go on at the level they had.
    {
        Controls c;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.length = kSeconds1;
        c.density = 0.81f;
        c.time = 0.08f;
        c.size = 0.65f;
        c.shape = 1.0f;
        Rig e(c);
        long at = 0;
        playOn(*e, soft, at, 66000);
        double most = 0.0;
        for (int i = 0; i < 60; ++i)
        {
            e->controls.freeze = i & 1;
            most = std::max(most, corner(playOn(*e, soft, at, 3500 + 13 * i).l));
        }
        check(most < 0.006, f("grain: FREEZE leaves a corner of %.4f", most));
    }

    // A roll whose hits come closer together: a grain that has to go for the next one is not cut.
    {
        Controls c;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.trigger = kHand;
        c.density = 1.0f;
        c.size = 0.8f;
        c.shape = 0.6f;
        Rig e(c);
        e->route(kRouteInstrument);
        long at = 0;
        playOn(*e, soft, at, 66000);
        Random random;
        double most = 0.0;
        for (int i = 0; i < 1500; ++i)
        {
            const int gap = 2 + static_cast<int>(200.0f * random.unit());
            e->noteOn(60, 0.8f);
            most = std::max(most, corner(playOn(*e, soft, at, gap / 2).l));
            e->noteOff(60);
            most = std::max(most, corner(playOn(*e, soft, at, gap - gap / 2).l));
        }
        check(most < 0.005, f("grain: a fast roll leaves a corner of %.4f", most));
    }
}

// A cloud keeps its level when its grains start together, and when they fall in or out of step.
void testCloudsKeepTheirLevel()
{
    const auto levels = [](Engine& e, long& at, double& least, double& most) { // of 25 ms in the first half second, against the level it settles at
        const Stereo out = playOn(e, hissing, at, 4 * 44100);
        const double settled = rms(out.l, 2 * 44100, out.l.size());
        least = 1e9;
        most = 0.0;
        for (size_t i = 0; i < 22050; i += 551)
        {
            const double level = rms(out.l, i, i + 1102);
            most = std::max(most, level);
            if (i >= 1102)
                least = std::min(least, level);
        }
        least = decibels(least / settled);
        most = decibels(most / settled);
    };
    static const char* const kEvent[] = {"FREEZE", "PITCH +12", "from LOOP", "more DENSITY"};
    for (float size : {0.2f, 0.6f})
        for (float density : {0.03f, 1.0f})
            for (int event = 0; event < 4; ++event)
            {
                Controls c;
                c.mode = event == 2 ? kLoop : kSwarm;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.time = 0.2f;
                c.size = size;
                c.shape = 0.5f;
                c.density = event == 3 ? 0.5f : density;
                c.length = kSeconds2;
                Rig e(c);
                long at = 0;
                playOn(*e, hissing, at, 3 * 44100);
                e->controls.freeze = event == 0;
                e->controls.pitch = event == 1 ? 12.0f : 0.0f;
                e->controls.mode = kSwarm;
                e->controls.density = density;
                double least, most;
                levels(*e, at, least, most);
                const std::string what = f("swarm, size %.1f, density %.2f, ", size, density) + kEvent[event];
                if (event < 2) // the rest begins with nothing
                    check(least > -6.0, what + f(": a hole of %.1f dB", least));
                check(most < 7.0 && (event < 2 || most < 4.0), what + f(": a burst of %.1f dB", most));
            }

    // A grain by itself is played as it was recorded.
    for (int mode : {static_cast<int>(kGrain), static_cast<int>(kSwarm)})
    {
        const float loud = mode == kGrain ? 0.6f : 0.51f; // the module's own gain is 2 or 1.7
        const auto tone = [](long i) { return 0.3f * static_cast<float>(std::sin(6.283185307 * 1000 * static_cast<double>(i % 44100) / kRate)); };
        Controls c;
        c.mode = mode;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.trigger = kHand;
        c.density = c.shape = 0.5f;
        c.size = 0.7f;
        Rig e(c);
        long at = 0;
        playOn(*e, tone, at, 44100);
        e->seed(true);
        float most = 0.0f;
        for (float x : playOn(*e, tone, at, 22050).l)
            most = std::max(most, std::fabs(x));
        check(most > 0.95f * loud && most < 1.1f * loud, std::string(kModeNames[mode]) + f(": one grain peaks at %.3f instead of %.3f", most, loud));
    }

    // Grains a round number of frames apart are not in step.
    const auto rate = [](float density) {
        Controls c;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.time = c.shape = 0.5f;
        c.size = 0.97f;
        c.density = density;
        c.length = kSeconds8;
        Rig e(c);
        long at = 0;
        playOn(*e, hissing, at, 9 * 44100);
        e->controls.freeze = true;
        playOn(*e, hissing, at, 4 * 44100);
        return decibels(rms(playOn(*e, hissing, at, 3 * 44100).l, 0, 3 * 44100));
    };
    const double round = rate(0.1627f), near = rate(0.16f);
    check(std::fabs(round - near) < 1.5, f("grains 8192 frames apart: %.1f dB, others %.1f", round, near));

    // Many grains of the built-in waves are as loud at one pitch as a hair beside it.
    double power[2] = {};
    for (int detuned = 0; detuned < 2; ++detuned)
        for (int key : {40, 48, 55, 60})
        {
            Controls c;
            c.source = kWavesOnly;
            c.mix = 1.0f;
            c.reverb = 0.0f;
            c.size = 0.95f;
            c.density = 1.0f;
            c.shape = 0.5f;
            c.time = 0.2f;
            c.pitchRnd = detuned ? 0.08f : 0.0f;
            Rig e(c);
            e->route(kRouteInstrument);
            e->reset();
            e->noteOn(key, 0.8f);
            long at = 0;
            const auto nothing = [](long) { return 0.0f; };
            playOn(*e, nothing, at, 3 * 44100);
            const double level = rms(playOn(*e, nothing, at, 6 * 44100).l, 0, 6 * 44100);
            power[detuned] += level * level;
        }
    const double apart = 0.5 * decibels(power[1] / power[0]);
    check(std::fabs(apart) < 2.0, f("waves a hair apart are %.1f dB louder", apart));
}

// SPECTRAL with SHAPE turned down: what SEED throws up does not swallow the sound that follows.
void testGlitchLeavesTheSound()
{
    for (float shape : {0.0f, 0.2f})
    {
        Controls c;
        c.mode = kSpectral;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        c.shape = shape;
        c.trigger = kHand;
        Rig e(c);
        long at = 0;
        playOn(*e, hissing, at, 3 * 44100);
        const double before = rms(playOn(*e, hissing, at, 44100).l, 0, 44100);
        double least = 1e9;
        for (int i = 0; i < 12; ++i)
        {
            e->seed(true);
            playOn(*e, hissing, at, 64);
            e->seed(false);
            playOn(*e, hissing, at, 8820);
            const Stereo out = playOn(*e, hissing, at, 44100 + 777 * i);
            for (size_t k = 0; k + 4410 <= out.l.size(); k += 2205)
                least = std::min<double>(least, rms(out.l, k, k + 4410));
        }
        check(decibels(least / before) > -8.0, f("shape %.1f: after SEED the sound falls by %.1f dB", shape, decibels(least / before)));
    }
}

// A reset right after a choke, as a host does at a stop: the sound that was cut off does not end in the next one.
void testResetAfterChoke()
{
    const auto nothing = [](long) { return 0.0f; };
    for (int mode = 0; mode < kModes; ++mode)
        for (int gap : {0, 16, 40})
        {
            Controls c;
            c.mode = mode;
            c.mix = 1.0f;
            c.density = 0.8f;
            Rig used(c), fresh(c);
            long at = 0;
            playOn(*used, lowTone, at, 2 * 44100 + 21);
            used->silence();
            if (gap > 0)
                playOn(*used, nothing, at, gap);
            used->reset();
            const Stereo a = playOn(*used, nothing, at, 1024), b = playOn(*fresh, nothing, at, 1024);
            check(a.l == b.l && a.r == b.r, std::string(kModeNames[mode]) + f(": a reset %.0f frames after a choke still sounds", gap));
        }
}

// A sound that gets loud is turned down without a corner in its wave, which would tick.
void testSoftCeiling()
{
    double most = 0.0;
    for (const double hertz : {60.0, 131.0, 330.0})
        for (const double top : {1.0, 1.2, 1.6})
        {
            Limiter limiter;
            limiter.init(static_cast<float>(kRate), 0.9f);
            std::vector<float> out;
            alignas(16) float l[kBlock], r[kBlock];
            for (int block = 0; block < 700; ++block)
            {
                for (int k = 0; k < kBlock; ++k)
                {
                    const double t = (block * kBlock + k) / kRate, swell = std::min(t / 0.4, 1.0);
                    l[k] = r[k] = static_cast<float>(top * swell * std::sin(2.0 * 3.141592653589793 * hertz * t));
                }
                limiter.process(l, r);
                out.insert(out.end(), l, l + kBlock);
            }
            for (size_t i = 0; i + 4 < out.size(); ++i)
                most = std::max(most, std::fabs(static_cast<double>(out[i]) - 4.0 * out[i + 1] + 6.0 * out[i + 2] - 4.0 * out[i + 3] + out[i + 4]));
        }
    check(most < 0.0015, f("a sound that gets loud is turned down without a corner: %.5f", most));
}

// A choke ends everything within 3 ms, without a step, and a live input can be heard again after it.
void testChokeEnds()
{
    const auto nothing = [](long) { return 0.0f; };
    for (int triggers = 0; triggers < 2; ++triggers)
        for (int frames : {1, 17, 31})
        {
            Controls c;
            c.mode = kDelay;
            c.mix = 1.0f;
            c.reverb = c.time = c.shape = 0.0f;
            c.density = 0.6f;
            c.triggerOut = triggers;
            Rig e(c);
            long at = 0;
            playOn(*e, lowTone, at, 44100 * 3 - 64);
            const Stereo before = playOn(*e, lowTone, at, frames);
            e->silence();
            const Stereo after = playOn(*e, nothing, at, 256);
            const float step = std::max(std::fabs(after.l[0] - before.l.back()), biggestStep(after.l));
            check(step < 0.03f, f("a choke after %.0f frames, trigger out %.0f: a step of %.3f", frames, triggers, step));
        }
    for (float mix : {0.0f, 0.5f, 1.0f})
    {
        Controls c;
        c.mix = mix;
        c.reverb = 1.0f;
        Rig e(c);
        long at = 0;
        playOn(*e, hissing, at, 44100 + 17);
        e->silence();
        const Stereo after = playOn(*e, nothing, at, 44100);
        check(rms(after.l, 128, after.l.size()) < 1e-6, f("mix %.1f: the reverb plays on after a choke, %.1f dB", mix, decibels(rms(after.l, 128, after.l.size()))));
    }
    for (int note = 0; note < 2; ++note)
    {
        Controls c;
        c.mix = 1.0f;
        Rig e(c);
        e->route(kRouteInstrument);
        e->reset();
        long at = 0;
        if (note)
        {
            e->noteOn(60, 1.0f);
            playOn(*e, nothing, at, 22050);
            e->noteOff(60);
        }
        e->silence();
        const Stereo out = playOn(*e, lowTone, at, 4 * 44100);
        check(rms(out.l, 3 * 44100, out.l.size()) > 0.02, f("a live input after a choke, note before %.0f: %.4f", note, rms(out.l, 3 * 44100, out.l.size())));
    }
}

// A soft note is softer than a hard one, also where grains crowd.
void testVelocity()
{
    for (int mode = 0; mode < kModes; ++mode)
        for (float density : {0.0f, 0.65f})
        {
            if (mode == kSpectral && density == 0.0f)
                continue; // there the spectrum is hardly ever renewed, so a note does not get through
            double level[2];
            for (int hard = 0; hard < 2; ++hard)
            {
                Controls c;
                c.mode = mode;
                c.source = 2;
                c.trigger = kHand;
                c.mix = 1.0f;
                c.reverb = 0.0f;
                c.size = 0.8f;
                c.bank = 4;
                c.density = density;
                Rig e(c);
                e->route(kRouteInstrument);
                const Stereo out = run(*e, Stereo(2 * 44100), {64}, [&](size_t at) {
                    if (at == 640)
                        e->noteOn(60, hard ? 1.0f : 0.25f);
                });
                level[hard] = 20 * std::log10(rms(out.l, 0, out.l.size()) + 1e-9);
            }
            check(level[1] - level[0] > 4.0, std::string(kModeNames[mode]) + f(": a hard note is %.1f dB louder than a soft one", level[1] - level[0]));
        }
}

// In SPECTRAL a held note only transposes. SEED and ticks bend the spectrum.
void testNotesOnlyPlay()
{
    const Stereo in = music(3.0);
    std::vector<float> out[3];
    for (int way = 0; way < 3; ++way) // without a key, with the key that leaves the pitch alone, with SEED
    {
        Controls c;
        c.mode = kSpectral;
        c.mix = 1.0f;
        c.reverb = 0.0f;
        Rig e(c);
        const Stereo heard = run(*e, in, {64}, [&](size_t at) {
            if (at == 44160 && way == 1)
                e->noteOn(60, 0.8f);
            if (at == 44160 && way == 2)
                e->seed(true);
        });
        out[way] = heard.l;
    }
    check(out[0] == out[1], "a held note does not bend the spectrum");
    check(out[0] != out[2], "SEED does");
}

// The loudest input there is, and low tones that build up in the reverb: the wet sound bends and stays below 2.
void testLoud()
{
    for (int mode = 0; mode < kModes; ++mode)
        for (const float hz : {60.0f, 440.0f})
            for (const float mix : {0.5f, 1.0f})
            {
                Controls c;
                c.mode = mode;
                c.mix = mix;
                c.reverb = 1.0f;
                c.feedback = 0.9f;
                c.gain = 4.0f;
                Rig e(c);
                float x[64], l[64], r[64], most = 0.0f;
                for (int i = 0; i < 689 * 6; ++i)
                {
                    for (int k = 0; k < 64; ++k)
                        x[k] = std::sin(6.2831853f * hz * static_cast<float>((i * 64 + k) % 44100) / 44100.0f);
                    e->process(x, x, l, r, 64);
                    for (int k = 0; k < 64; ++k)
                        most = std::max({most, std::fabs(l[k]), std::fabs(r[k])});
                }
                check(most < (mix < 1.0f ? 2.5f : 2.0f), f("mode %.0f, MIX %.1f: the loudest input stays in range", mode, mix) + f(": %.3f at %.0f Hz", most, hz));
            }
}

// Hard use: everything moves at random, and nothing may break.
// Echo times that jump by seconds from block to block, on a full tape.
void testJumps()
{
    for (const bool mono : {false, true})
        for (const int trigger : {kFree, kClock})
        {
            Controls c;
            c.mode = kDelay;
            c.length = kSeconds16;
            c.mono = mono;
            c.trigger = trigger;
            c.mix = 1.0f;
            c.density = 0.5f;
            c.modShape = kModSquare;
            c.modRate = 7.0f;
            c.toDensity = 1.0f;
            Rig a(c);
            Random random;
            const Stereo in = music(mono ? 40.0 : 24.0);
            size_t busy = in.l.size() / 2;
            const Stereo out = run(*a, in, {64}, [&](size_t i) {
                if (i * 64 < busy || i % 7)
                    return;
                a->controls.time = random.unit();
                a->controls.division = random.unit() < 0.5f ? 16.0f : 0.0625f;
                a->controls.density = random.unit();
            });
            check(finite(out) && peak(out.l, 0, out.l.size()) < 3.0f, f("echo times that jump: %.2f", peak(out.l, 0, out.l.size())));
        }
}

// Everything at once. More of it: cirrus-dsp-test --storms COUNT [FIRST]
void testStorm(uint32_t seed)
{
    Stereo in = music(40.0);
    Controls c;
    Rig a(c);
    Random random;
    random.state = seed;
    const float pace = seed % 3 == 0 ? 0.2f : seed % 3 == 1 ? 1.0f : 6.0f;
    Recording kept;
    float most = 0;
    const Stereo out = run(*a, in, {64, 17, 3, 64, 1, 31, 32, 33}, [&](size_t i) {
        if (i == 0)
            return;
        auto chance = [&](float p) { return random.unit() < p * pace; };
        Controls& x = a->controls;
        if (chance(0.003f)) x.mode = static_cast<int>(random.unit() * kModes);
        if (chance(0.01f)) x.time = random.unit();
        if (chance(0.01f)) x.size = random.unit() * 1.02f > 1.0f ? 1.0f : random.unit();
        if (chance(0.01f)) x.density = random.unit();
        if (chance(0.01f)) x.shape = random.unit();
        if (chance(0.01f)) x.pitch = random.centred() * 24.0f;
        if (chance(0.01f)) x.feedback = random.unit();
        if (chance(0.01f)) x.mix = random.unit();
        if (chance(0.01f)) x.reverb = random.unit();
        if (chance(0.004f)) x.freeze = ! x.freeze;
        if (chance(0.01f)) x.timeRnd = random.centred();
        if (chance(0.01f)) x.sizeRnd = random.centred();
        if (chance(0.01f)) x.shapeRnd = random.centred();
        if (chance(0.01f)) x.pitchRnd = random.centred();
        if (chance(0.005f)) x.trigger = static_cast<int>(random.unit() * 3);
        if (chance(0.002f)) x.character = static_cast<int>(random.unit() * kCharacters);
        if (chance(0.002f)) x.length = static_cast<int>(random.unit() * kBufferLengths);
        if (chance(0.002f)) x.mono = ! x.mono;
        if (chance(0.005f)) x.modShape = static_cast<int>(random.unit() * kModShapes);
        if (chance(0.01f)) x.modRate = random.unit() * 20.0f;
        if (chance(0.01f)) x.toTime = ! x.toTime;
        if (chance(0.01f)) x.toPitch = ! x.toPitch;
        if (chance(0.01f)) x.toSize = ! x.toSize;
        if (chance(0.01f)) x.toShape = ! x.toShape;
        if (chance(0.01f)) x.toDensity = random.centred();
        if (chance(0.01f)) x.toFeedback = random.centred();
        if (chance(0.003f)) x.source = static_cast<int>(random.unit() * kSources);
        if (chance(0.01f)) x.bank = static_cast<int>(random.unit() * kBanks);
        if (chance(0.01f)) x.wave = random.unit();
        if (chance(0.005f)) x.single = ! x.single;
        if (chance(0.005f)) x.gain = random.unit() * 20.0f;
        if (chance(0.003f)) x.autoGain = ! x.autoGain;
        if (chance(0.004f)) x.triggerOut = ! x.triggerOut;
        if (chance(0.01f)) a->noteOn(static_cast<int>(random.unit() * 128), random.unit());
        if (chance(0.01f)) a->noteOff(static_cast<int>(random.unit() * 128));
        if (chance(0.01f)) a->seed(random.unit() < 0.5f);
        if (chance(0.002f)) a->silence();
        if (chance(0.0015f)) a->capture(kept);
        if (chance(0.0015f) && ! kept.empty()) a->recall(kept);
        if (chance(0.0003f / pace)) a->reset();
        if (chance(0.01f)) a->song({static_cast<double>(random.unit()) * 64.0, 2.0 / kRate, random.unit() < 0.7f});
    });
    check(finite(out), f("storm %.0f stays finite", seed));
    for (size_t i = 0; i < out.l.size(); ++i)
        most = std::max({most, std::fabs(out.l[i]), std::fabs(out.r[i])});
    check(most < 4.0f, f("storm %.0f stays in bounds: %.2f", seed, most));
}

// The sky's shapes are painted eight columns at a time, only where they show. This paints them the plain way, pixel by pixel.
struct Plain
{
    static constexpr int kWidth = 700, kHeight = 300;
    std::vector<uint32_t> pixels = std::vector<uint32_t>(kWidth * kHeight);
    void ink(int x, int y, uint32_t argb, int a)
    {
        uint32_t& p = pixels[static_cast<size_t>(y * kWidth + x)];
        uint32_t made = 0xff000000u;
        for (int s = 0; s < 24; s += 8)
            made |= ((((argb >> s) & 255u) * static_cast<unsigned>(a) + ((p >> s) & 255u) * static_cast<unsigned>(256 - a)) >> 8) << s;
        p = made;
    }
    void outline(const Rect& r, const Skyline& line, uint32_t argb)
    {
        const float ground = static_cast<float>(r.h);
        for (int x = 0; x < std::min(r.w, line.columns); ++x)
        {
            const float high = std::clamp(std::min(line.top[x], line.top[x + 1]), 0.0f, ground), low = std::clamp(std::max(line.top[x], line.top[x + 1]), 0.0f, ground);
            for (int y = 0; y < r.h; ++y)
            {
                const float in = (static_cast<float>(y + 1) - high) / (low - high + 1.0f);
                if (in > 0.0f)
                    ink(r.x + x, r.y + y, argb, static_cast<float>(y) >= low ? 256 : static_cast<int>(std::min(in, 1.0f) * 256.0f));
            }
        }
    }
    void ribbon(const Rect& clip, float x0, float step, const float* y, const float* half, int n, uint32_t argb)
    {
        for (int x = clip.x; x < clip.x + clip.w; ++x)
            for (int i = n - 2; i >= 0; --i) // each column belongs to the last piece that begins before its middle
            {
                const float from = x0 + static_cast<float>(i) * step, in = static_cast<float>(x) + 0.5f - from;
                if (static_cast<float>(x) < std::ceil(from - 0.5f) || static_cast<float>(x) >= std::ceil(x0 + static_cast<float>(i + 1) * step - 0.5f))
                    continue;
                if (half[i] >= 0.06f || half[i + 1] >= 0.06f)
                {
                    const float mid = y[i] + in * ((y[i + 1] - y[i]) * (1.0f / step)), h = half[i] + in * ((half[i + 1] - half[i]) * (1.0f / step));
                    const int top = static_cast<int>(std::max(mid - h, static_cast<float>(clip.y)) * 256.0f), low = static_cast<int>(std::min(mid + h, static_cast<float>(clip.y + clip.h)) * 256.0f);
                    for (int row = clip.y; row < clip.y + clip.h; ++row)
                        if (const int a = std::min(low, row * 256 + 256) - std::max(top, row * 256); a > 0)
                            ink(x, row, argb, a);
                }
                break;
            }
    }
};

void testShapes()
{
    Random random;
    auto to = [&](int n) { return std::min(static_cast<int>(random.unit() * static_cast<float>(n)), n - 1); };
    auto in = [&](float a, float b) { return a + (b - a) * random.unit(); };
    auto ink = [&] { return 0xff000000u | static_cast<uint32_t>(to(1 << 24)); };
    int banksOff = 0, ribbonsOff = 0, drawn = 0;
    for (int k = 0; k < 160; ++k)
    {
        Plain plain;
        for (uint32_t& p : plain.pixels)
            p = 0xff305070u;
        std::vector<uint32_t> pixels = plain.pixels;
        const std::vector<uint32_t> before = pixels;
        Canvas c(pixels.data(), Plain::kWidth, Plain::kHeight, Plain::kWidth);
        Rect r;
        r.x = to(60);
        r.y = to(40);
        r.w = 1 + to(Plain::kWidth - r.x);
        r.h = k % 5 ? 1 + to(110) : Plain::kHeight - r.y; // the tall ones are painted in two halves
        c.setClip(r);
        int most = 0;
        if (k % 2)
        {
            std::vector<Skyline> lines(6, Skyline(r.w, static_cast<float>(r.h)));
            for (Skyline& line : lines)
                for (int i = to(30); i > 0; --i)
                {
                    const float x = in(-20.0f, static_cast<float>(r.w) + 20.0f), y = in(-0.2f, 1.1f) * static_cast<float>(r.h);
                    line.dome(x, y, in(1.0f, 30.0f));
                }
            const Canvas::Bank banks[3] = {{&lines[0], ink(), &lines[3], ink()}, {&lines[1], ink()}, {&lines[2], ink(), &lines[5], ink()}};
            c.banks(r, {banks[0], banks[1], banks[2]});
            for (const Canvas::Bank& bank : banks)
            {
                if (bank.rim)
                    plain.outline(r, *bank.rim, bank.light);
                plain.outline(r, *bank.line, bank.ink);
            }
        }
        else
        {
            float y[60], half[60];
            const int n = 2 + to(58);
            const float middle = static_cast<float>(r.y) + in(-0.1f, 1.1f) * static_cast<float>(r.h), swing = in(0.0f, k % 3 ? 8.0f : 150.0f), weight = in(0.0f, k % 7 ? 5.0f : 60.0f);
            for (int i = 0; i < n; ++i)
            {
                y[i] = middle + swing * in(-1.0f, 1.0f);
                half[i] = to(4) ? weight * random.unit() : 0.0f;
            }
            const float x = in(-60.0f, static_cast<float>(Plain::kWidth) + 60.0f), step = in(0.3f, 16.0f); // some lie beside the clip
            const uint32_t argb = ink();
            c.ribbon(x, step, y, half, n, argb);
            plain.ribbon(r, x, step, y, half, n, argb);
        }
        for (size_t i = 0; i < pixels.size(); ++i)
            for (int s = 0; s < 32; s += 8)
                most = std::max(most, std::abs(static_cast<int>((pixels[i] >> s) & 255u) - static_cast<int>((plain.pixels[i] >> s) & 255u)));
        (k % 2 ? banksOff : ribbonsOff) = std::max(k % 2 ? banksOff : ribbonsOff, most);
        drawn += pixels != before;
    }
    check(drawn > 90, "the shapes show"); // the others lie outside
    check(ribbonsOff == 0, "a ribbon in strips is the one painted pixel by pixel");
    check(banksOff <= 4, "banks in strips are those painted pixel by pixel"); // which has no estimates in it
    std::printf("    shapes: %d drawn, banks off by at most %d of 255, ribbons by %d\n", drawn, banksOff, ribbonsOff);
}

// The sky goes evenly by the host's clock, although the engine tells its place in steps of 512 frames.
void testSky()
{
    Engine::View view;
    Weather sky;
    sky.open({516, 108, {44, 14, 456, 80}});
    Weather::Aim aim;
    aim.mode = kGrain;
    aim.time = 0.2f;
    aim.size = 0.5f;
    aim.piece = 0.05f;
    for (auto& v : view.loudness)
        v.store(120);
    view.recorded.store(65535);
    view.place[0].store(13107);
    uint32_t clock = 5000;
    double seconds = 0.0;
    const double tape = 4.0 * 44100.0;
    auto sound = [&](double ms) {
        seconds += ms * 0.001;
        const double frames = std::floor(seconds * 44100.0 / 512.0) * 512.0;
        view.head.store(static_cast<uint16_t>(std::fmod(frames, tape) / tape * 65535.0));
        clock += static_cast<uint32_t>(ms);
    };
    // For more than two rounds of the tape, with the uneven steps of a page that is drawn on every second frame of a screen
    double least = 1.0, most = 0.0, before = 0.0;
    for (int i = 0; i < 300; ++i)
    {
        const double ms = i % 3 ? 33.0 : 34.0;
        sound(ms);
        view.level[0].store(i % 20 < 8 ? 200 : 0);
        sky.advance(view, aim, clock);
        const double step = (sky.drift() - before) * 4.0 / (ms * 0.001); // 1 is the speed of the tape
        before = sky.drift();
        if (i > 20)
        {
            least = std::min(least, step);
            most = std::max(most, step);
        }
        check(sky.moving(), "the sky moves while there is a sound");
    }
    check(least > 0.9 && most < 1.1, f("the clouds go evenly: %.3f to %.3f of the tape's speed", least, most));
    check(std::fabs(sky.drift() - std::floor(sky.drift()) - view.head.load() / 65535.0) < 0.01, "and stay where the recording is");

    // The same moment again is the same picture, and a value glides to where it was set.
    const uint32_t picture = sky.picture();
    aim.time = 0.9f;
    sky.advance(view, aim, clock);
    check(sky.picture() == picture && sky.sunX() < 0.21f, "a moment has one picture");
    float last = sky.sunX();
    for (int i = 0; i < 12; ++i)
    {
        sound(33.0);
        sky.advance(view, aim, clock);
        check(sky.sunX() >= last && sky.sunX() <= 0.9f, "the sun glides without going too far");
        last = sky.sunX();
    }
    check(sky.sunX() == 0.9f, "and arrives");

    // FREEZE stops the clouds, and once nothing sounds the sky comes to rest.
    aim.frozen = true;
    view.level[0].store(0);
    const double held = sky.drift();
    int steps = 0;
    do
    {
        clock += 33;
        sky.advance(view, aim, clock);
    } while (sky.moving() && ++steps < 400);
    check(steps < 250 && sky.night() == 1.0f && sky.drift() - held < 0.02, f("a frozen sky comes to rest after %.0f pictures", static_cast<double>(steps)));
    const uint32_t rest = sky.picture();
    clock += 33;
    sky.advance(view, aim, clock);
    check(sky.picture() == rest && ! sky.moving(), "and stays as it is");

    // Without a clock, the picture that everything settles to, at once
    Weather still;
    still.open({516, 108, {44, 14, 456, 80}});
    view.level[0].store(200);
    still.advance(view, aim, 0);
    const uint32_t first = still.picture();
    still.advance(view, aim, 0);
    check(still.sunX() == 0.9f && ! still.moving() && still.picture() == first, "a host without a clock gets a still sky");

    // A picture may be too small to have any sky. (The build with checks for undefined behaviour looks at the numbers inside.)
    Weather none;
    none.open({0, 0, {0, 0, -5, -3}});
    for (uint32_t now = 1; now < 400; now += 33)
        none.advance(view, aim, now);
}
} // namespace

bool same(const Recording& a, const Recording& b)
{
    return a.audio == b.audio && a.textures == b.textures && a.frames == b.frames && a.mode == b.mode && a.character == b.character &&
           a.length == b.length && a.stereo == b.stereo && a.waves == b.waves && a.sampleRate == b.sampleRate;
}

// Packing loses nothing, whatever is on the tape, and damaged bytes do no harm.
void testPacking()
{
    Random random;
    random.state = 4711;
    for (int i = 0; i < 400; ++i)
    {
        Recording r;
        r.character = static_cast<uint8_t>(i % kCharacters);
        r.stereo = i % 3 != 0;
        r.frames = kBlock * static_cast<int>(random.unit() * 40.0f);
        const int kind = i / 4 % 6;
        const size_t words = static_cast<size_t>(r.frames) * (r.stereo ? 2 : 1);
        for (size_t k = 0; k < words; ++k)
        {
            float x = random.unit() * 2.0f - 1.0f; // 0: noise at full level
            if (kind == 1)
                x = x < 0.0f ? -1.0f : 1.0f; // the ends of the range
            if (kind == 2)
                x = 0.0f;
            if (kind == 3)
                x = 0.7f * std::sin(static_cast<float>(k / 2) * 0.03f) + x * 0.001f;
            if (kind == 4)
                x *= k % 700 < 3 ? 1.0f : 0.0001f; // clicks in near silence
            if (kind == 5)
                x *= std::exp(-static_cast<float>(k) * 0.002f);
            int w = std::clamp(static_cast<int>(x * 32768.0f), -32768, 32767);
            if (r.character == kWornTape && i % 8 < 4)
                w = MuLaw::value(MuLaw::code(w));
            else if (r.character != kClean)
                w &= ~7;
            r.audio.push_back(static_cast<int16_t>(w));
        }
        if (i % 5 == 0)
            for (int k = 0; k < 1000; ++k)
                r.textures.push_back(static_cast<uint8_t>(k * k));
        const Packed p = pack(r);
        Recording back;
        if (r.empty())
        {
            check(p.empty() && ! unpack(p, back), "nothing packs to nothing");
            continue;
        }
        check(unpack(p, back) && same(r, back), "packing loses nothing, recording " + std::to_string(i));
        check(pack(back).sameSound(p), "packing again gives the same");
        // Never much more than the plain words, also for noise.
        check(p.audio.size() <= words * 2 * 6 / 5 + 16, "noise does not grow: " + std::to_string(p.audio.size()) + " of " + std::to_string(2 * words));
        if (p.audio.empty())
            continue;
        for (int n = 0; n < 20; ++n)
        {
            Packed bad = p;
            if (n % 3 == 0)
                bad.audio.resize(1 + static_cast<size_t>(random.unit() * 0.99f * static_cast<float>(p.audio.size())));
            else
                bad.audio[static_cast<size_t>(random.unit() * 0.999f * static_cast<float>(p.audio.size()))] ^= static_cast<uint8_t>(1 + static_cast<int>(random.unit() * 254.0f));
            if (n % 7 == 0)
                bad.frames += kBlock * 1000;
            unpack(bad, back); // must come back; the sanitizers watch the rest
        }
    }
    // Music on the tape, in every character.
    const Stereo heard = music(6.0);
    const auto play = [&](Rig& rig, double from, double seconds) {
        Stereo part;
        const auto a = static_cast<long>(from * kRate), b = a + static_cast<long>(seconds * kRate);
        part.l.assign(heard.l.begin() + a, heard.l.begin() + b);
        part.r.assign(heard.r.begin() + a, heard.r.begin() + b);
        run(*rig, part, {64});
    };
    for (int c = 0; c < kCharacters; ++c)
    {
        Controls controls;
        controls.character = c;
        controls.length = kSeconds4;
        Rig rig(controls);
        play(rig, 0.0, 5.0);
        rig->controls.freeze = true;
        play(rig, 0.0, 0.1);
        Recording r, back;
        const uint32_t at = rig->recording();
        check(rig->capture(r) && ! r.empty(), "there is a recording");
        const Packed p = pack(r);
        check(unpack(p, back) && same(r, back), "a tape packs without loss");
        const double part = static_cast<double>(p.audio.size()) / static_cast<double>(r.audio.size() * 2);
        std::printf("    a tape of character %d packs to %.0f %% (%zu bytes)\n", c, 100.0 * part, p.audio.size());
        check(part < (c == kClean ? 0.85 : 0.6), "a tape becomes smaller");
        play(rig, 1.0, 1.0);
        Recording later;
        check(rig->recording() == at && rig->capture(later) && same(r, later), "a frozen tape stays the same, and is known to");
        rig->controls.freeze = false;
        play(rig, 2.0, 0.1);
        check(rig->recording() != at, "it moves again once it is not frozen");
    }
    // SPECTRAL's textures stand still too.
    Controls controls;
    controls.mode = kSpectral;
    Rig rig(controls);
    play(rig, 0.0, 2.0);
    rig->controls.freeze = true;
    play(rig, 0.0, 1.0);
    Recording r, later;
    const uint32_t at = rig->recording();
    rig->capture(r);
    rig->seed(true);
    rig->controls.time = 0.9f;
    play(rig, 1.0, 1.0);
    check(rig->capture(later) && rig->recording() == at && same(r, later), "a frozen spectrum stays the same, and is known to");
}

int main(int argc, char** argv)
{
    if (argc > 2 && ! std::strcmp(argv[1], "--storms"))
    {
        const int first = argc > 3 ? std::atoi(argv[3]) : 1;
        for (int i = 0; i < std::atoi(argv[2]); ++i)
            testStorm(static_cast<uint32_t>(first + i));
        std::printf("%d checks, %d failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (argc > 3 && ! std::strcmp(argv[1], "--part"))
        choosePart(argv[2], argv[3]);
    void (*const tests[])() = {
        testTape, testRings, testRingsLate, testPacking, testSpectralRoundTrip, testReverb, testDry,
        testInPlace, testModesSound, testDelayTime, testFreeze, testRecordings, testRecordingsSurvive,
        testBrokenInput, testByHand, testFrozenFromTheStart, testPadding, testLongClock, testHeldWaves, testWaves,
        testRest, testNotesOnlyPlay, testEvenGrains, testGrainsKeepLevel, testMovedSpectrum, testSpectrumNeverMute, testQuickMoves,
        testChokeEnds, testCloudsKeepTheirLevel, testGlitchLeavesTheSound, testResetAfterChoke, testSoftEnds, testSoftCeiling, testVelocity, testEvenLevel, testLoud, testJumps, testFirstEcho, [] { testStorm(77); }, testShapes, testSky,
    };
    for (const auto test : tests)
        if (mine())
            test();
    // These take turns inside.
    testSplits();
    testLikeNew();
    testChokeSilent();
    testPitch();
    testChord();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
