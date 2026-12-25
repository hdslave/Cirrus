// SPDX-License-Identifier: MIT
//
// Measures the sound: noise, distortion, headroom, frequency response, images of transposed sound, and clicks when
// something is switched while it plays. Prints tables; tests/dsp_test.cpp holds the limits.
//   cirrus-quality [tape|play|modes|level|clicks|clicks-up|clicks-down|clicks-frozen|thumps]
#include "dsp/engine.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace cirrus;

namespace
{
constexpr double kPi2 = 6.283185307179586;
constexpr double kRate = 44100.0;
constexpr int kN = 32768; // sines have a whole number of periods in this many frames

double dB(double power) { return power > 1e-30 ? 10.0 * std::log10(power) : -300.0; }
double toLevel(double decibels) { return std::pow(10.0, decibels / 20.0); }

// The power of the partial with `m` periods in kN frames.
double partial(const std::vector<float>& x, size_t from, double m)
{
    double c = 0.0, s = 0.0;
    for (int i = 0; i < kN; ++i)
    {
        const double a = kPi2 * std::fmod(m * i, kN) / kN;
        c += x[from + i] * std::cos(a);
        s += x[from + i] * std::sin(a);
    }
    return 2.0 * (c * c + s * s) / (static_cast<double>(kN) * kN);
}
struct Reading
{
    double level, harmonics, noise; // dB; the last two relative to the first
};
Reading read(const std::vector<float>& x, size_t from, double m)
{
    double mean = 0.0, all = 0.0;
    for (int i = 0; i < kN; ++i)
        mean += x[from + i];
    mean /= kN;
    for (int i = 0; i < kN; ++i)
        all += (x[from + i] - mean) * (x[from + i] - mean);
    all /= kN;
    const double first = partial(x, from, m);
    double more = 0.0;
    for (int h = 2; h <= 12 && h * m < kN / 2; ++h)
        more += partial(x, from, h * m);
    return {dB(2.0 * first), dB(more) - dB(first), dB(std::max(all - first - more, 1e-30)) - dB(first)};
}

struct Rig
{
    std::unique_ptr<Engine> engine{new Engine};
    std::vector<float> l, r;
    int64_t now = 0;
    using Source = std::function<void(int64_t, float&, float&)>;
    Source source;
    explicit Rig(Source s) : source(std::move(s))
    {
        engine->controls.mix = 1.0f;
        engine->init(kRate);
    }
    void run(int frames)
    {
        float a[64], b[64], x[64], y[64];
        for (; frames > 0; frames -= 64)
        {
            const int n = std::min(frames, 64);
            for (int k = 0; k < n; ++k, ++now)
            {
                a[k] = b[k] = 0.0f;
                source(now, a[k], b[k]);
            }
            engine->process(a, b, x, y, n);
            l.insert(l.end(), x, x + n);
            r.insert(r.end(), y, y + n);
        }
    }
};
Rig::Source sine(double m, double level)
{
    return [m, level](int64_t i, float& a, float& b) {
        a = b = static_cast<float>(level * std::sin(kPi2 * std::fmod(m * static_cast<double>(i), kN) / kN));
    };
}

Rig::Source both(Rig::Source p, Rig::Source q)
{
    return [p, q](int64_t i, float& a, float& b) {
        float c = 0.0f, d = 0.0f;
        p(i, a, b);
        q(i, c, d);
        a += c;
        b += d;
    };
}

const char* const kModeName[kModes] = {"grain", "delay", "swarm", "stretch", "loop", "spectral"};
const char* const kCharacterName[kCharacters] = {"clean", "cold", "tape", "worn"};

// Six poles, at 6 kHz: enough to tell a click from a slope, and hiss from sound.
template <bool high> std::vector<double> band(const std::vector<float>& x, double hertz = 6000.0)
{
    std::vector<double> y(x.begin(), x.end());
    const double k = std::tan(kPi2 / 2.0 * hertz / kRate);
    for (double q : {0.5176, 0.7071, 1.9319})
    {
        const double n = 1.0 / (1.0 + k / q + k * k);
        const double b0 = high ? n : k * k * n, b1 = high ? -2.0 * n : 2.0 * k * k * n;
        const double a1 = 2.0 * (k * k - 1.0) * n, a2 = (1.0 - k / q + k * k) * n;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (double& v : y)
        {
            const double o = b0 * v + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = v;
            y2 = y1;
            y1 = o;
            v = o;
        }
    }
    return y;
}

int failures = 0;
void atMost(double value, double limit, const char* what)
{
    if (value <= limit)
        return;
    ++failures;
    std::printf("\nFAIL  %s: %.1f, not above %.1f was expected\n", what, value, limit);
}

// The recording itself: a sine in, an echo of it out.
void tape()
{
    double gain[kCharacters][2] = {};
    std::printf("DELAY, all wet: distortion / noise against the sine, in dB\n%-8s", "input");
    for (const char* c : kCharacterName)
        std::printf(" %18s", c);
    std::printf("\n");
    for (double level : {0.0, -6.0, -20.0, -40.0, -60.0, -80.0, -96.0})
    {
        std::printf("%5.0f dB", level);
        for (int c = 0; c < kCharacters; ++c)
        {
            Rig rig(sine(741, toLevel(level)));
            rig.engine->controls.mode = kDelay;
            rig.engine->controls.character = c;
            rig.engine->controls.time = 0.0f;
            rig.engine->controls.length = kSeconds1;
            rig.engine->controls.shape = 0.0f;
            rig.engine->controls.density = 0.5f; // one echo, a second later
            rig.run(3 * 44100);
            rig.run(kN);
            const Reading v = read(rig.l, rig.l.size() - kN, 741);
            std::printf("   %7.1f %7.1f", v.harmonics, v.noise);
            if (level >= -60.0 && c != kWornTape)
                atMost(v.harmonics, c == kClean ? -115.0 - level * 1.0 + 20.0 : -35.0, "distortion on the tape");
            if (level == -96.0 || level == 0.0)
                gain[c][level == 0.0] = v.level - level;
        }
        std::printf("\n");
    }
    std::printf("level kept, at -96 and at 0 dB:");
    for (const auto& g : gain)
        std::printf("   %6.2f %6.2f", g[0], g[1]);
    std::printf("\nhiss below 6 kHz, dBFS:       ");
    for (int c = 0; c < kCharacters; ++c)
    {
        Rig rig(sine(149, toLevel(-60.0)));
        rig.engine->controls.mode = kDelay;
        rig.engine->controls.character = c;
        rig.engine->controls.time = 0.0f;
        rig.engine->controls.length = kSeconds1;
        rig.engine->controls.shape = 0.0f;
        rig.engine->controls.density = 0.5f;
        rig.run(3 * 44100 + kN);
        const std::vector<double> y = band<false>(rig.l);
        const std::vector<float> z(y.begin(), y.end());
        double all = 0.0;
        const size_t from = z.size() - kN;
        for (size_t i = from; i < z.size(); ++i)
            all += static_cast<double>(z[i]) * z[i];
        const double hiss = dB(2.0 * std::max(all / kN - partial(z, from, 149), 1e-30));
        std::printf("          %7.1f", hiss);
        if (c == kClean)
            atMost(hiss, -95.0, "hiss of the clean tape");
    }
    std::printf("\n");
}

// Reading the tape at other speeds and between frames.
void playing()
{
    std::printf("Tape read directly, -6 dB sine: level, and everything else against it, in dB\n%-10s", "hertz");
    const double ratios[] = {1.0, 0.5, 0.75, 1.5, 2.0};
    std::printf(" %15s", "1.0 + half");
    for (double r : ratios)
        std::printf(" %15.2f", r);
    std::printf("\n");
    for (int m : {148, 744, 2228, 3716, 7432, 11144})
    {
        const int words = 2 * 4 * kN;
        std::vector<int16_t> data(Tape::wordsNeeded(words));
        Tape t;
        t.data = data.data();
        t.words = words;
        t.stereo = true;
        for (int b = 0; b < 4 * kN / kBlock; ++b)
        {
            float x[kBlock];
            for (int k = 0; k < kBlock; ++k)
                x[k] = static_cast<float>(0.5 * std::sin(kPi2 * std::fmod(static_cast<double>(m) * (b * kBlock + k), kN) / kN));
            t.write(x, x, kClean, 1.0f, 1.0f, true);
        }
        std::printf("%-10.0f", m * kRate / kN);
        for (int i = -1; i < 5; ++i)
        {
            const double ratio = i < 0 ? 1.0 : ratios[i];
            std::vector<float> l(kN), r(kN);
            alignas(16) float e[kBlock];
            for (float& v : e)
                v = 1.0f;
            int position = 64;
            uint32_t phase = i < 0 ? 32768 : 0;
            const auto step = static_cast<int32_t>(ratio * 65536.0);
            for (int k = 0; k < kN; k += kBlock)
            {
                play(t, {position, phase, step, e, 1.0f, 0.0f, 0.0f, 1.0f, &l[k], &r[k], kBlock});
                advance(t, position, phase, step, kBlock);
            }
            const double p = partial(l, 0, m * ratio < kN / 2.0 ? m * ratio : 0.0);
            double all = 0.0;
            for (float v : l)
                all += static_cast<double>(v) * v;
            all /= kN;
            std::printf("  %6.2f %6.1f", dB(2.0 * p) + 6.02, dB(std::max(all - p, 1e-30)) - dB(p));
            // Images at half speed, and nothing that folds back at double speed.
            if (ratio == 0.5)
                atMost(dB(std::max(all - p, 1e-30)) - dB(p), m < 4000 ? -65.0 : (m < 8000 ? -40.0 : -21.0), "images at half speed");
            if (ratio == 2.0 && m * ratio >= kN / 2.0)
                atMost(dB(2.0 * all) + 6.02, -50.0, "sound that folds back");
        }
        std::printf("\n");
    }
}

// How loud, and how much louder at most, each mode comes out.
void level()
{
    std::printf("All wet, a chord of three sines: output level against the input, for four input peaks, and the largest output peak\n");
    const double in[] = {-40.0, -12.0, -3.0, 0.0};
    for (int mode = 0; mode < kModes; ++mode)
    {
        std::printf("%-9s", kModeName[mode]);
        for (double d : in)
        {
            const double g = toLevel(d) / 3.0;
            Rig rig([g](int64_t i, float& a, float& b) {
                double v = 0.0;
                for (double m : {164.0, 246.0, 327.0})
                    v += std::sin(kPi2 * std::fmod(m * static_cast<double>(i), kN) / kN);
                a = b = static_cast<float>(g * v);
            });
            rig.engine->controls.mode = mode;
            rig.engine->controls.time = 0.1f;
            rig.run(4 * 44100);
            const size_t from = rig.l.size();
            rig.run(4 * 44100);
            double all = 0.0, peak = 0.0;
            for (size_t i = from; i < rig.l.size(); ++i)
            {
                all += static_cast<double>(rig.l[i]) * rig.l[i];
                peak = std::max(peak, std::fabs(static_cast<double>(rig.l[i])));
            }
            all /= static_cast<double>(rig.l.size() - from);
            std::printf("   %6.1f %6.1f", dB(all) - dB(1.5 * g * g), 20.0 * std::log10(std::max(peak, 1e-9)));
        }
        std::printf("\n");
    }
}

// Noise that comes with a quiet sine in every mode: what is above 6 kHz, where the sine and its envelopes have nothing.
void modes()
{
    std::printf("Quiet notes: noise above 6 kHz in dBFS (a 200 Hz sine at -30 dB, all wet, as each mode starts)\n%-9s", "");
    for (const char* c : kCharacterName)
        std::printf(" %8s", c);
    std::printf("\n");
    for (int mode = 0; mode < kModes; ++mode)
    {
        std::printf("%-9s", kModeName[mode]);
        for (int c = 0; c < kCharacters; ++c)
        {
            Rig rig(sine(149, toLevel(-30.0)));
            rig.engine->controls.mode = mode;
            rig.engine->controls.character = c;
            rig.run(6 * 44100);
            const std::vector<double> y = band<true>(rig.l);
            double all = 0.0;
            const size_t from = y.size() - 3 * 44100;
            for (size_t i = from; i < y.size(); ++i)
                all += y[i] * y[i];
            std::printf(" %8.1f", dB(2.0 * all / static_cast<double>(y.size() - from)));
        }
        std::printf("\n");
    }
}

// Clicks: the largest sample above 6 kHz while something is switched, against the largest before. At the recorded pitch and
// transposed: some players and the pitch shifter only work then.
// `bright`: two high tones go in instead, and what counts is the low end: a level that jumps thumps there.
void clicks(float pitch, bool frozen = false, bool bright = false)
{
    struct Change
    {
        const char* name;
        void (*set)(Engine&, int step);
        int every; // frames between steps
    };
    static const Change kChanges[] = {
        {"nothing", [](Engine&, int) {}, 22050},
        {"freeze", [](Engine& e, int i) { e.controls.freeze = (i & 1) == 0; }, 22050},
        {"character", [](Engine& e, int i) { e.controls.character = (i + 1) % 4; }, 22050},
        {"length", [](Engine& e, int i) { e.controls.length = 1 + i % 4; }, 22050},
        {"mono", [](Engine& e, int i) { e.controls.mono = (i & 1) == 0; }, 22050},
        {"source", [](Engine& e, int i) { e.controls.source = (i & 1) == 0 ? kWavesOnly : kAudio; }, 22050},
        {"trigger", [](Engine& e, int i) { e.controls.trigger = (i + 1) % 3; }, 22050},
        {"seed", [](Engine& e, int i) { e.seed((i & 1) == 0); }, 5512},
        {"time step", [](Engine& e, int i) { e.controls.time = (i & 1) == 0 ? 0.6f : 0.1f; }, 22050},
        {"size step", [](Engine& e, int i) { e.controls.size = (i & 1) == 0 ? 0.3f : 0.7f; }, 22050},
        {"pitch step", [](Engine& e, int i) { e.controls.pitch = (i & 1) == 0 ? 7.0f : 0.0f; }, 22050},
        {"pitch walk", [](Engine& e, int i) { static const float to[] = {5, 7, 12, 7, 5, -5, -12, -7, 24, 19, 3, 4}; e.controls.pitch = to[i % 12]; }, 11025},
        {"fine sweep", [](Engine& e, int i) { e.controls.pitch = 5.0f + 0.02f * static_cast<float>(i % 100); }, 441},
        {"density step", [](Engine& e, int i) { e.controls.density = (i & 1) == 0 ? 0.9f : 0.3f; }, 22050},
        {"shape step", [](Engine& e, int i) { e.controls.shape = (i & 1) == 0 ? 0.2f : 0.6f; }, 22050},
        {"from nothing", [](Engine& e, int i) { e.controls.density = (i & 1) == 0 ? (e.controls.mode == kDelay ? 0.1f : 0.0f) : 0.72f; }, 22050},
        {"shape end", [](Engine& e, int i) { e.controls.shape = (i & 1) == 0 ? 0.6f : 1.0f; }, 22050},
        {"choke", [](Engine& e, int) { e.silence(); }, 11039}, // at another place in the block each time
        {"echoing", [](Engine& e, int i) { e.controls.feedback = 0.5f; e.controls.length = 1 + (i & 1); }, 22050},
        {"feedback step", [](Engine& e, int i) { e.controls.feedback = (i & 1) == 0 ? 0.6f : 0.0f; }, 22050},
        {"mix step", [](Engine& e, int i) { e.controls.mix = (i & 1) == 0 ? 0.0f : 1.0f; }, 22050},
        {"reverb step", [](Engine& e, int i) { e.controls.reverb = (i & 1) == 0 ? 0.8f : 0.0f; }, 22050},
        {"input gain", [](Engine& e, int i) { e.controls.gain = (i & 1) == 0 ? 2.0f : 1.0f; }, 22050},
        {"time sweep", [](Engine& e, int i) { e.controls.time = 0.1f + 0.4f * static_cast<float>(i % 200) / 200.0f; }, 441},
        {"size sweep", [](Engine& e, int i) { e.controls.size = 0.2f + 0.6f * static_cast<float>(i % 200) / 200.0f; }, 441},
        {"grain-delay", [](Engine& e, int i) { e.controls.size = (i & 1) == 0 ? 1.0f : 0.7f; }, 22050},
        {"notes", [](Engine& e, int i) { (i & 1) == 0 ? e.noteOn(48 + (i % 7), 0.8f) : e.noteOff(48 + ((i - 1) % 7)); }, 5512},
        {"quick freeze", [](Engine& e, int i) { e.controls.freeze = (static_cast<uint32_t>(i) * 2654435761u) >> 31 != 0; }, 353},
        {"scatter time", [](Engine& e, int i) { e.controls.timeRnd = (i & 1) == 0 ? 1.0f : -1.0f; }, 22050},
        {"scatter size", [](Engine& e, int i) { e.controls.sizeRnd = (i & 1) == 0 ? 1.0f : -1.0f; }, 22050},
        {"scatter all", [](Engine& e, int i) { e.controls.shapeRnd = e.controls.pitchRnd = (i & 1) == 0 ? 0.6f : -0.6f; e.controls.spread = (i & 1) == 0 ? 1.0f : 0.0f; }, 22050},
        {"density ends", [](Engine& e, int i) { e.controls.density = (i & 1) == 0 ? 0.0f : 1.0f; }, 22050},
        {"song start", [](Engine& e, int i) { e.controls.trigger = kClock; e.song({0.0, 2.0 / 44100.0, (i & 1) == 0}); }, 22050},
        {"mode", [](Engine& e, int i) { e.controls.mode = (e.controls.mode + 1) % kModes; (void) i; }, 22050},
    };
    std::printf("%s, all wet, PITCH %+.0f%s\n%-14s",
                bright ? "Thumps: the largest sample below 600 Hz in dBFS (5.2 and 7.9 kHz at -6 dB together)"
                       : "Clicks: the largest sample above 6 kHz in dBFS (a 100 Hz sine at -12 dB)",
                static_cast<double>(pitch), frozen ? ", FREEZE" : "", "");
    for (const char* m : kModeName)
        std::printf(" %8s", m);
    std::printf("\n");
    // CLICKS=name shows where each click of that change is.
    const std::string where = std::getenv("CLICKS") ? std::getenv("CLICKS") : "";
    for (const Change& c : kChanges)
    {
        if (! where.empty() && where != c.name)
            continue;
        std::printf("%-14s", c.name);
        for (int mode = 0; mode < kModes; ++mode)
        {
            Rig rig(bright ? both(sine(3863, 0.25), sine(5869, 0.25)) : sine(74, toLevel(-12.0)));
            rig.engine->controls.mode = mode;
            rig.engine->controls.pitch = pitch;
            rig.run(3 * 44100);
            rig.engine->controls.freeze = frozen;
            rig.run(44100);
            const size_t from = rig.l.size();
            for (int i = 0; static_cast<int>(rig.l.size() - from) < 6 * 44100; ++i)
            {
                c.set(*rig.engine, i);
                rig.run(c.every);
            }
            const std::vector<double> y = bright ? band<false>(rig.l, 600.0) : band<true>(rig.l);
            double most = 0.0;
            for (size_t i = from; i < y.size(); ++i)
                most = std::max(most, std::fabs(y[i]));
            std::printf(" %8.1f", 20.0 * std::log10(std::max(most, 1e-9)));
            // SPECTRAL's glitches and its warp do put the sine up there, and GRAIN then plays the bright built-in wave it recorded.
            const bool wild = (mode == kSpectral && (std::strcmp(c.name, "seed") == 0 || std::strcmp(c.name, "song start") == 0 || std::strcmp(c.name, "grain-delay") == 0)) ||
                              (mode == kGrain && pitch > 0.0f && std::strcmp(c.name, "source") == 0);
            // The built-in waves have a low end of their own, and in LOOP a tone sweeps down through nothing while TIME glides.
            const bool low = std::strcmp(c.name, "source") == 0 || (mode == kLoop && std::strstr(c.name, "time") != nullptr);
            if (! wild && ! (bright && low))
                atMost(20.0 * std::log10(std::max(most, 1e-9)), bright ? -25.0 : -45.0, c.name);
            if (where == c.name) // the worst of each step: which one, frames after it, dBFS
                for (int i = 0; from + static_cast<size_t>(i * c.every) < y.size(); ++i)
                {
                    const size_t a = from + static_cast<size_t>(i * c.every), b = std::min(y.size(), a + static_cast<size_t>(c.every));
                    size_t at = a;
                    for (size_t k = a; k < b; ++k)
                        if (std::fabs(y[k]) > std::fabs(y[at]))
                            at = k;
                    std::printf("\n    %s, step %d: %.1f dB, %d frames later", kModeName[mode], i,
                                20.0 * std::log10(std::max(std::fabs(y[at]), 1e-9)), static_cast<int>(at - a));
                }
        }
        std::printf("\n");
        std::fflush(stdout);
    }
}
} // namespace

int main(int argc, char** argv)
{
    const std::string what = argc > 1 ? argv[1] : "";
    const struct
    {
        const char* name;
        void (*run)();
    } all[] = {{"tape", tape}, {"play", playing}, {"modes", modes}, {"level", level}, {"clicks", [] { clicks(0.0f); }},
               {"clicks-up", [] { clicks(5.0f); }}, {"clicks-down", [] { clicks(-7.0f); }}, {"clicks-frozen", [] { clicks(0.0f, true); }},
               {"thumps", [] { clicks(0.0f, false, true); }}};
    for (const auto& a : all)
        if (what.empty() || what == a.name)
        {
            a.run();
            std::printf("\n");
        }
    if (failures > 0)
        std::printf("%d failed\n", failures);
    return failures > 0;
}
