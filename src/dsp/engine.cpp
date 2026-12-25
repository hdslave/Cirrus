// SPDX-License-Identifier: MIT
#include "engine.h"

#include <cmath>
#include <cstring>
#include <new>
#include <time.h>

namespace cirrus
{

namespace
{
constexpr float kCrossing = 1.5f, kCrossingFade = 0.75f; // seconds
constexpr float kHeardInput = 0.003f;                    // -50 dB: above the hiss of an open input
constexpr float kForgetInput = 10.0f;                    // seconds
constexpr float kSweep = 5.0f;                          // semitones a block that SHAPE's filters may move
constexpr int kDuckBlocks = 6;                           // 4 ms at 44.1 kHz
constexpr float kDelaySize = 0.99f, kGrainSize = 0.98f;

inline size_t aligned(size_t bytes) { return (bytes + 63) & ~static_cast<size_t>(63); }

inline float approach(float now, float target, float coefficient)
{
    const float d = target - now;
    return std::fabs(d) < 0.00001f ? target : now + d * coefficient;
}

CIRRUS_INLINE F4 soft4(F4 x)
{
    x = vmax(vmin(x, splat(3.0f)), splat(-3.0f));
    const F4 x2 = x * x;
    return ratioOf(x * (splat(27.0f) + x2), splat(27.0f) + splat(9.0f) * x2);
}

// The limiter takes a few frames to act. What gets past it bends towards 2 here; nothing up to 1 changes.
CIRRUS_NOINLINE void bendPeaks(float* l, float* r)
{
    const F4 one = splat(1.0f), minus = splat(-1.0f);
    for (float* x : {l, r})
        for (int k = 0; k < kBlock; k += 4)
        {
            const F4 v = load(x + k), core = vmax(vmin(v, one), minus), over = v - core;
            store(x + k, core + ratioOf(over, one + vabs(over)));
        }
}

// Louder than any sound, and what a broken neighbour may send: neither may get into the recording or the reverb.
constexpr float kLoudest = 64.0f;
CIRRUS_NOINLINE void mend(float* x)
{
    for (int k = 0; k < kBlock; ++k)
        x[k] = std::isfinite(x[k]) ? clampf(x[k], -kLoudest, kLoudest) : 0.0f;
}

// How far a copy of a tape that is running stays ahead of the record head, in frames.
constexpr int kMargin = 4096;

// An echo that dies away after the input has been silent for this long (seconds) may end; until then the recording is
// dithered.
constexpr float kStillListens = 0.25f;

// How loud each mode's wet sound is made, so that it is about as loud as the dry sound with the default settings.
constexpr float kWetGain[kModes] = {2.0f, 1.5f, 1.7f, 1.6f, 1.2f, 1.8f};
} // namespace

// ---------------------------------------------------------------- setting up

bool Engine::init(double sampleRate)
{
    sampleRate_ = static_cast<float>(sampleRate);
    blockSeconds_ = kBlock / sampleRate_;
    most_ = (static_cast<int>(kLongest * sampleRate_) * 2) & ~(4 * kBlock - 1);

    const size_t tape = aligned(Tape::wordsNeeded(most_) * sizeof(int16_t));
    const size_t spectral = aligned(Spectral::floatsNeeded() * sizeof(float));
    const size_t textures = aligned(static_cast<size_t>(Spectral::textureFloats()) * sizeof(float));
    const size_t turns = aligned(Spectral::kHalf * sizeof(uint16_t));
    const size_t reverb = aligned(Reverb::floatsNeeded(sampleRate_) * sizeof(float));
    const size_t diffuser = aligned(Diffuser::floatsNeeded(sampleRate_) * sizeof(float));
    const size_t shifter = aligned(PitchShifter::wordsNeeded() * sizeof(int16_t));
    const size_t all = 2 * tape + spectral + 2 * (textures + turns) + reverb + diffuser + shifter + 64;
    memory_.reset(new (std::nothrow) char[all]);
    if (! memory_)
        return false;
    // Touching every page now means the audio thread never waits for one.
    std::memset(memory_.get(), 0, all);
    char* p = memory_.get() + ((64 - (reinterpret_cast<uintptr_t>(memory_.get()) & 63)) & 63);
    auto take = [&p](size_t bytes) {
        char* const q = p;
        p += bytes;
        return q;
    };
    tape_.data = reinterpret_cast<int16_t*>(take(tape));
    spare_.data = reinterpret_cast<int16_t*>(take(tape));
    spectral_.init(reinterpret_cast<float*>(take(spectral)));
    for (int i = 0; i < 2; ++i)
    {
        standbyTextures_[i] = reinterpret_cast<float*>(take(textures));
        standbyTurns_[i] = reinterpret_cast<uint16_t*>(take(turns));
    }
    reverb_.init(sampleRate_, reinterpret_cast<float*>(take(reverb)));
    diffuser_.init(sampleRate_, reinterpret_cast<float*>(take(diffuser)));
    shifter_.init(sampleRate_, reinterpret_cast<int16_t*>(take(shifter)));

    for (int i = 0; i < kCharacters; ++i)
        darkening_[i] = 1.0f - std::pow(1.0f - (i == kWornTape ? 0.75f : 0.9f), (i == kCold ? 32000.0f : 24000.0f) / sampleRate_);
    double edge = 40.0 * Spectral::kSize / sampleRate;
    const double grow = std::pow(Spectral::kBins / edge, 1.0 / kOverview);
    for (int i = 0; i <= kOverview; ++i, edge *= grow)
        bands_[i] = static_cast<int16_t>(std::min(static_cast<int>(edge), Spectral::kBins - (i < kOverview ? 1 : 0)));
    generator_.init(sampleRate_);
    grains_.init(sampleRate_);
    delay_.init(sampleRate_);
    looper_.init(sampleRate_);
    stretcher_.init(sampleRate_);
    machine_.init(sampleRate_);
    voice_.init(sampleRate_);
    modulator_.init(sampleRate_);
    gain_.init(sampleRate_);
    standbyState_.store(kFreeBuffer, std::memory_order_relaxed);
    layout_ = Layout();
    frozen_ = false;
    reset();
    return true;
}

void Engine::reset()
{
    // A frozen recording outlives a reset: the host resets on seeks and when it wakes the plug-in up.
    const bool keep = frozen_ && controls.freeze;
    if (! keep)
    {
        generation_.fetch_add(1, std::memory_order_acq_rel);
        tape_.forget();
        frozen_ = false;
        spectral_.reset();
        texturesFilled_ = 0;
        publish(true);
        generation_.fetch_add(1, std::memory_order_acq_rel);
    }
    first_ = true;
    grains_.reset();
    looper_.reset();
    stretcher_.reset();
    reverb_.clear();
    shifter_.clear();
    machine_.init(sampleRate_);
    voice_.reset();
    modulator_.reset();
    generator_.init(sampleRate_);
    delay_.init(sampleRate_);
    for (Ramp* ramp : {&dry_, &wet_, &mono_, &inGain_, &voiceLevel_, &heard_, &direct_, &feedback_, &cloud_, &room_})
        *ramp = Ramp();
    lowMix_ = highMix_ = 0.0f;
    feedbackLimiter_.init(sampleRate_, 0.95f);
    wetLimiter_.init(sampleRate_, 0.9f);
    for (int c = 0; c < 2; ++c)
    {
        dcBlock_[c] = Svf();
        dcBlock_[c].set(40.0f / sampleRate_, 0.5f);
        feedbackFilter_[c] = Svf();
        lowPass_[c] = highPass_[c] = Svf();
    }
    pitchWalk_.init(0.2f / sampleRate_);
    std::memset(in_, 0, sizeof in_);
    std::memset(out_, 0, sizeof out_);
    std::memset(back_, 0, sizeof back_);
    std::memset(hand_, 0, sizeof hand_);
    std::memset(ticks_, 0, sizeof ticks_);
    darkL_ = darkR_ = 0.0f;
    sourceLevel_ = 1.0f;
    deaf_ = false;
    at_ = 0;
    random_.state = 0x21;
    duck_ = 0.0f;
    freezeLevel_ = frozen_ ? 1.0f : 0.0f;
    tailStored_ = tailBlend_ = joint_ = 0;
    opened_ = 0.0f; // in a moment: most sounds begin with the playback
    opens_ = 1.0f;
    crossing_ = -kCrossing;
    wasDelay_ = false;
    noteCount_ = 0;
    noteSeen_ = false;
    tapeNotes_ = true;
    noteLevel_ = 1.0f;
    seedHeld_ = seedStart_ = glitchAsked_ = hushed_ = false;
    freeBeat_ = 0.0;
    lastTick_ = -1;
    wasPlaying_ = false;
    pulse_ = 0;
    pulseGap_ = 1 << 20;
    quietIn_ = quietOut_ = keep ? 0 : 1 << 24; // an empty tape has nothing to wait for
    unheard_ = 1 << 24;
    if (! keep)
        wavesOn_ = playsWaves();
    column_ = -1;
    if (! keep)
        for (auto& v : view_.loudness)
            v.store(0, std::memory_order_relaxed);
    publish(true);
}

// ---------------------------------------------------------------- notes and seeds

void Engine::noteOn(int key, float velocity)
{
    noteOff(key);
    if (noteCount_ == kNotes)
    {
        std::copy(notes_ + 1, notes_ + kNotes, notes_);
        --noteCount_;
    }
    notes_[noteCount_++] = {static_cast<int16_t>(key), velocity};
    lastKey_ = key;
    lastVelocity_ = velocity;
    noteSeen_ = true;
    hushed_ = false;
    seedStart_ = true;
    tapeNotes_ = tapeNotes_ || frozen_;
}

void Engine::noteOff(int key)
{
    for (int i = 0; i < noteCount_; ++i)
        if (notes_[i].key == key)
        {
            std::copy(notes_ + i + 1, notes_ + noteCount_, notes_ + i);
            --noteCount_;
            break;
        }
    if (noteCount_ > 0)
    {
        lastKey_ = notes_[noteCount_ - 1].key;
        lastVelocity_ = notes_[noteCount_ - 1].velocity;
    }
}

void Engine::notesOff() { noteCount_ = 0; }

// Everything between the tape and the reverb starts afresh.
void Engine::stopWet()
{
    grains_.reset();
    delay_.reset();
    looper_.reset();
    stretcher_.reset();
    shifter_.clear();
    diffuser_.clear();
    cutFeedback();
    for (int c = 0; c < 2; ++c)
    {
        lowPass_[c].reset();
        highPass_[c].reset();
    }
    lowAt_ = 0.0f;
    highAt_ = -108.0f;
    lowMix_ = highMix_ = 0.0f;
    wetLimiter_.reset();
}

// Nothing of what played goes around once more. The filters on the way would ring.
void Engine::cutFeedback()
{
    std::memset(back_, 0, sizeof back_);
    feedbackLimiter_.reset();
    for (int c = 0; c < 2; ++c)
    {
        dcBlock_[c].reset();
        feedbackFilter_[c].reset();
    }
    darkL_ = darkR_ = 0.0f;
}

void Engine::silence()
{
    notesOff();
    seedHeld_ = false;
    stopWet();
    machine_.clear();
    reverb_.clear();
    voice_.reset();
    // What a key started stays silent until the next one, FREEZE or not. A track's effect gets no keys and plays on.
    hushed_ = (frozen_ && (route_ == kRouteInstrument || noteSeen_)) || (wavesOn_ && wavesNeedNotes());
    // The output comes down from where it stands, in two milliseconds, and what else waits in the block is dropped.
    for (int c = 0; c < 2; ++c)
    {
        fall_[c] = out_[c][at_];
        for (int k = at_ + 1; k < kBlock; ++k)
            out_[c][k] = fall_[c] * smoothStep(1.0f - static_cast<float>(k - at_) * (1.0f / kFall));
    }
    fallen_ = kBlock - 1 - at_;
    duck_ = wet_.now = voiceLevel_.now = 0.0f;
    // The input that still waits for its block belongs to what was cut off: high feedback would build it up again.
    sourceLevel_ = heard_.now = 0.0f;
    deaf_ = true;
    pulse_ = 0;
    if (! frozen_)
    {
        generation_.fetch_add(1, std::memory_order_acq_rel);
        tape_.forget();
        if (mode_ == kSpectral)
        {
            spectral_.reset();
            texturesFilled_ = 0;
        }
        generation_.fetch_add(1, std::memory_order_acq_rel);
    }
}

void Engine::seed(bool held)
{
    hushed_ = hushed_ && ! held;
    seedStart_ = seedStart_ || (held && ! seedHeld_);
    tapeNotes_ = tapeNotes_ || (held && frozen_);
    glitchAsked_ = glitchAsked_ || held;
    seedHeld_ = held;
}

// The key at which the sound comes out as it is on the tape. A live wave is recorded at the pitch of the last note, so
// only the other notes of a chord move it.
int Engine::rootKey() const
{
    if (! wavesOn_)
        return 60;
    if (frozen_)
        return frozenKey_;
    return mode_ == kGrain ? 48 : wavesKey();
}

// The key that the wave voice sounds at, with PITCH where that moves it too.
int Engine::wavesKey() const
{
    const int key = noteSeen_ ? lastKey_ : 48;
    return mode_ == kGrain ? std::min(std::max(key + static_cast<int>(std::lround(now_.pitch)), 0), 127) : key;
}

// How loud the wave voice is. On the tape it is as loud as leaves the hardest note just below the limiter.
float Engine::waveLevel() const
{
    return (noteSeen_ ? 0.25f + 0.75f * lastVelocity_ : 1.0f) * (mode_ == kGrain ? 1.0f : 0.9f / kWetGain[mode_]);
}

int Engine::notesNow(float* semitones, float* levels) const
{
    const int root = rootKey();
    const bool carried = wavesOnTape() && ! frozen_; // the wave has the note's level already
    for (int i = 0; i < noteCount_; ++i)
    {
        semitones[i] = static_cast<float>(notes_[i].key - root);
        levels[i] = carried ? 1.0f : 0.25f + 0.75f * notes_[i].velocity;
    }
    return noteCount_;
}

// Marks the clock ticks that fall between two frames of this block.
void Engine::clockSeeds(int from, int to)
{
    const int n = to - from;
    if (song_.playing && ! wasPlaying_)
        lastTick_ = -1;
    if (! song_.playing && wasPlaying_)
        freeBeat_ = song_.beat;
    wasPlaying_ = song_.playing;
    const double beat = song_.playing ? song_.beat : freeBeat_;
    const double scale = 1.0 / static_cast<double>(std::max(controls.division, 0.01f));
    auto tickAt = [&](int k) {
        const double at = (beat + song_.perFrame * k) * scale + 1e-6;
        const int i = static_cast<int>(at);
        return at < i ? i - 1 : i;
    };
    std::memset(ticks_ + from, 0, static_cast<size_t>(n));
    if (tickAt(n - 1) != lastTick_ || tickAt(0) != lastTick_)
        for (int k = 0; k < n; ++k)
        {
            const int i = tickAt(k);
            if (i != lastTick_)
                ticks_[from + k] = kSeedHeld | kSeedStart;
            lastTick_ = i;
        }
    if (song_.playing)
        song_.beat += song_.perFrame * n;
    else
        freeBeat_ += song_.perFrame * n;
}

// ---------------------------------------------------------------- the host's side

void Engine::process(const float* inL, const float* inR, float* outL, float* outR, int frames)
{
    if (first_ && at_ == 0)
    {
        // The dry sound starts at its level.
        const Controls& c = controls;
        dry_.now = mixLevels(c.mode, c.mix, c.reverb, c.feedback, playsWaves()).dry;
        mono_.now = c.triggerOut ? 1.0f : 0.0f;
        dryLine_ = {dry_.now, 0.0f};
        monoLine_ = {mono_.now, 0.0f};
    }
    int done = 0;
    while (done < frames)
    {
        const int n = std::min(frames - done, kBlock - at_);
        const float *xl = inL + done, *xr = inR + done;
        float *yl = outL + done, *yr = outR + done;

        clockSeeds(at_, at_ + n);
        const uint8_t held = (seedHeld_ || noteCount_ > 0) ? kSeedHeld : 0;
        std::memset(hand_ + at_, held, static_cast<size_t>(n));
        if (seedStart_)
            hand_[at_] = kSeedHeld | kSeedStart;
        seedStart_ = false;

        // The frame that completes the block hears the new one's first, so everything is kBlock - 1 frames late.
        const int whole = at_ + n == kBlock ? n - 1 : n;
        auto mix = [&](int from, int to) {
            float* const wl = out_[0] + at_ + 1;
            float* const wr = out_[1] + at_ + 1;
            const bool pulses = monoLine_.from > 0.0f || monoLine_.step != 0.0f;
            const F4 dryFrom = splat(dryLine_.from), dryStep = splat(dryLine_.step), four = splat(4.0f);
            F4 at = ramp4(static_cast<float>(at_ + from + 1), 1.0f);
            for (; ! pulses && from + 4 <= to; from += 4)
            {
                const F4 l = load(xl + from), r = load(xr + from), g = dryFrom + dryStep * at;
                store(in_[0] + at_ + from, l);
                store(in_[1] + at_ + from, r);
                store(yl + from, l * g + load(wl + from));
                store(yr + from, r * g + load(wr + from));
                at = at + four;
            }
            for (int k = from; k < to; ++k)
            {
                const float l = xl[k], r = xr[k]; // the host's buffers may be one and the same
                in_[0][at_ + k] = l;
                in_[1][at_ + k] = r;
                const float g = dryLine_.at(at_ + k + 1);
                float a = l * g, b = r * g;
                if (pulses)
                {
                    const float m = monoLine_.at(at_ + k + 1);
                    a += (0.5f * (l + r) * g - a) * m;
                    b -= b * m;
                }
                yl[k] = a + wl[k];
                yr[k] = b + wr[k];
            }
        };
        mix(0, whole);
        if (whole < n)
        {
            const float l = xl[whole], r = xr[whole];
            in_[0][kBlock - 1] = l;
            in_[1][kBlock - 1] = r;
            const float g = dryLine_.at(kBlock), m = monoLine_.at(kBlock);
            block();
            const float a = l * g, b = r * g;
            yl[whole] = a + (0.5f * (l + r) * g - a) * m + out_[0][0];
            yr[whole] = b - b * m + out_[1][0];
            at_ = 0;
        }
        else
            at_ += n;
        done += n;
    }
}

// ---------------------------------------------------------------- one block

// On AUTO the waves stand in for an input that brings nothing. A live input says so only by its silence.
bool Engine::playsWaves() const
{
    if (controls.source != kAuto)
        return controls.source == kWavesOnly;
    if (route_ == kRouteTrack)
        return false;
    if (frozen_)
        return wavesOn_;
    if (static_cast<float>(unheard_) * blockSeconds_ < kForgetInput)
        return false;
    return route_ == kRouteInstrument || wavesOn_ || noteCount_ > 0;
}

// Waves that belong to notes are silent without them; on an effect's track they may also sound by themselves.
bool Engine::wavesNeedNotes() const { return controls.source == kAuto || route_ == kRouteInstrument || noteSeen_; }

Engine::Levels Engine::mixLevels(int mode, float mix, float reverb, float feedback, bool waves) const
{
    Levels v;
    if (mode == kGrain || mode == kDelay)
    {
        const float r3 = reverb * reverb * reverb;
        const bool rough = controls.character != kClean && ! waves;
        v.send = reverb * reverb * (waves ? 0.8f : 0.9f);
        v.time = rough ? 0.45f + 0.5f * r3 : 0.3f + 0.6f * r3;
        v.tone = rough ? 0.4f : 0.6f;
    }
    else
    {
        const float a = std::min(reverb * 0.95f + feedback * (2.0f - feedback) * freezeLevel_, 1.0f);
        v.send = a * 0.54f;
        v.time = 0.35f + 0.63f * a;
        v.tone = 0.6f + 0.37f * feedback;
    }
    v.direct = (1.0f - v.send) * (1.0f + v.send);
    v.heard = (1.0f - mix) * (1.0f + mix);
    v.dry = waves ? 0.0f : v.heard * v.direct;
    return v;
}

void Engine::smooth()
{
    const Controls& c = controls;
    const float k = first_ ? 1.0f : 0.1f;
    now_.time = approach(now_.time, c.time, k);
    now_.size = approach(now_.size, c.size, k);
    now_.density = approach(now_.density, c.density, k);
    now_.shape = approach(now_.shape, c.shape, k);
    now_.feedback = approach(now_.feedback, c.feedback, k);
    now_.mix = approach(now_.mix, c.mix, k);
    now_.reverb = approach(now_.reverb, c.reverb, k);
    now_.pitch = approach(now_.pitch, c.pitch, first_ ? 1.0f : 0.3f);
    now_.spread = approach(now_.spread, c.spread, k);
    now_.wave = approach(now_.wave, c.wave, k);
    now_.timeRnd = approach(now_.timeRnd, attenuverter(c.timeRnd), k);
    now_.sizeRnd = approach(now_.sizeRnd, attenuverter(c.sizeRnd), k);
    now_.shapeRnd = approach(now_.shapeRnd, attenuverter(c.shapeRnd), k);
    now_.pitchRnd = approach(now_.pitchRnd, attenuverter(c.pitchRnd), k);
}

Engine::Layout Engine::wantedLayout() const
{
    static constexpr float kByCharacter[kCharacters] = {4.0f, 8.0f, 10.7f, 16.0f};
    static constexpr float kFixed[kBufferLengths] = {0.0f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
    Layout l;
    l.stereo = ! controls.mono;
    l.character = controls.character;
    l.length = controls.length;
    const float seconds = controls.length == kAutoLength ? kByCharacter[controls.character] : kFixed[controls.length];
    // Always the memory of a stereo recording of that length: in mono it lasts twice as long.
    l.words = std::min(static_cast<int>(seconds * sampleRate_) * 2 & ~(4 * kBlock - 1), most_);
    return l;
}

// Changes of mode, buffer or recording happen while the wet sound is faded out.
void Engine::change()
{
    const Layout wanted = wantedLayout();
    const bool arrives = standbyState_.load(std::memory_order_acquire) == kReady;
    // Frozen before anything was recorded, the tape still needs its length.
    const bool relayout = ! (wanted == layout_) && (! frozen_ || layout_.words == 0);
    const bool remode = controls.mode != mode_ && ! (holdFreeze_ && holdBlocks_ < 8);
    if (! frozen_ && ! relayout)
        layout_ = wanted; // the same tape by another name
    if (first_ && ! arrives)
    {
        duck_ = 0.0f;
    }
    else if (! (arrives || relayout || remode))
    {
        duck_ = hushed_ ? 0.0f : std::min(duck_ + 1.0f / kDuckBlocks, 1.0f);
        return;
    }
    if (duck_ > 0.0f)
    {
        // The block that ends in silence still belongs to the old sound.
        duck_ = duck_ > 1.01f / kDuckBlocks ? duck_ - 1.0f / kDuckBlocks : 0.0f;
        return;
    }

    bool stops = true;
    if (arrives)
    {
        uint32_t expected = kReady;
        if (standbyState_.compare_exchange_strong(expected, kBusy, std::memory_order_acq_rel))
        {
            generation_.fetch_add(1, std::memory_order_acq_rel);
            if (standby_.mode == kSpectral)
                spectral_.reset(); // nothing of what it played before
            if (standby_.textures)
                for (int i = 0; i < 2; ++i)
                    spectral_.exchange(i, standbyTextures_[i], standbyTurns_[i]);
            texturesFilled_ = standby_.textures ? 1 << 16 : 0;
            {
                std::swap(tape_, spare_);
                layout_ = standby_.layout;
                for (int i = 0; i < kOverview; ++i)
                    view_.loudness[i].store(standby_.loudness[i], std::memory_order_relaxed);
                column_ = -1;
            }
            mode_ = standby_.mode;
            wavesOn_ = standby_.waves > 0;
            frozenKey_ = wavesOn_ ? standby_.waves - 1 : 48;
            tapeNotes_ = true;
            voice_.reset();
            frozen_ = true;
            freezeLevel_ = 1.0f;
            holdFreeze_ = true;
            holdBlocks_ = 0;
            tailStored_ = tailBlend_ = joint_ = 0;
            const uint32_t number = standby_.number;
            standbyState_.store(kFreeBuffer, std::memory_order_release);
            publish(true); // before anyone may read again, or an old recording would be taken for the new one
            arrivedAt_.store(generation_.fetch_add(1, std::memory_order_acq_rel) + 1 + written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            arrived_.store(number, std::memory_order_release);
        }
    }
    else
    {
        if (relayout)
        {
            generation_.fetch_add(1, std::memory_order_acq_rel);
            // SPECTRAL plays from its own memory, so its sound goes on. A gap in what feeds back would smear into a burst.
            stops = first_ || remode || mode_ != kSpectral || wanted.stereo != layout_.stereo;
            if (mode_ == kSpectral && wanted.stereo != layout_.stereo)
            {
                spectral_.reset(); // the other side holds what it heard long ago
                texturesFilled_ = 0;
            }
            layout_ = wanted;
            tape_.words = layout_.words;
            tape_.stereo = layout_.stereo;
            tape_.forget();
            for (auto& v : view_.loudness)
                v.store(0, std::memory_order_relaxed);
            column_ = -1;
            tailStored_ = tailBlend_ = joint_ = 0;
            if (! first_) // in the middle of a sound
            {
                opened_ = 0.0f;
                opens_ = 1.0f / static_cast<float>(kFadeIn);
            }
            publish(true);
            generation_.fetch_add(1, std::memory_order_acq_rel);
        }
        if (remode || first_)
        {
            if (controls.mode == kSpectral && mode_ != kSpectral && ! first_)
            {
                spectral_.reset();
                texturesFilled_ = 0;
            }
            mode_ = controls.mode;
            crossing_ = now_.size > kDelaySize && mode_ == kGrain ? kCrossing : -kCrossing;
        }
    }
    if (stops)
        stopWet();
}

void Engine::freeze()
{
    bool wanted = controls.freeze;
    if (holdFreeze_)
    {
        // The host's copy of FREEZE may arrive a little after the recording does.
        if (wanted || ++holdBlocks_ > 400)
            holdFreeze_ = false;
        else
            wanted = true;
    }
    if (wanted && ! frozen_)
    {
        frozen_ = true;
        frozenKey_ = wavesKey();
        tapeNotes_ = false; // first the grains that sound are held
        grains_.hold();
        tailStored_ = 0;
    }
    else if (! wanted && frozen_)
    {
        frozen_ = false;
        hushed_ = false;
        grains_.release();
        tailBlend_ = tailStored_;
        joint_ = tailStored_ == 0 && tape_.recorded > 0 ? kFadeIn : 0;
        jointL_ = tape_.latest(0);
        jointR_ = tape_.latest(tape_.stereo ? 1 : 0);
    }
    freezeLevel_ += ((frozen_ ? 1.0f : 0.0f) - freezeLevel_) * 0.5f * blockSeconds_; // two seconds
}

void Engine::inputBlock(bool waves, float* l, float* r)
{
    if (waves)
    {
        const bool gated = wavesNeedNotes();
        const bool keyed = gated || (controls.trigger == kHand);
        Spread wave;
        if (mode_ == kGrain)
        {
            wave = sTime_;
            wave.base = clamp01(sTime_.base + now_.wave);
        }
        else
            wave.base = now_.wave;
        const bool gate = ! keyed || noteCount_ > 0 || seedHeld_;
        static constexpr int kCrush[kCharacters] = {16, 7, 16, 4};
        const float key = noteCount_ > 0 || noteSeen_ ? static_cast<float>(lastKey_ - 48) : 0.0f;
        const float semitones = (mode_ == kGrain ? now_.pitch + (sPitch_.routed ? sPitch_.cv * std::max(sPitch_.amount, 0.0f) : 0.0f) : 0.0f) + key;
        voice_.render(controls.bank, kCrush[controls.character], frozen_, wave, semitones, gate, random_, l);
        const float next = approach(noteLevel_, waveLevel(), 0.2f), step = (next - noteLevel_) * (1.0f / kBlock);
        F4 g = ramp4(noteLevel_ + step, step);
        const F4 dg = splat(4.0f * step);
        noteLevel_ = next;
        for (int k = 0; k < kBlock; k += 4)
        {
            const F4 x = load(l + k) * g;
            store(l + k, x);
            store(r + k, x);
            g = g + dg;
        }
        return;
    }
    const float peak = peakOfBlock(in_[0], in_[1]);
    const float wanted = controls.autoGain ? gain_.process(peak) : controls.gain;
    if (! controls.autoGain)
        gain_.set(controls.gain);
    const Ramp::Line g = inGain_.to(first_ ? wanted : approach(inGain_.now, wanted, 0.1f));
    const float from = first_ ? wanted : g.from, step = first_ ? 0.0f : g.step;
    // Boosted sound bends instead of breaking.
    const bool boosted = std::max(from, wanted) > 1.0f;
    F4 v = ramp4(from + step, step);
    const F4 dv = splat(4.0f * step), half = splat(0.5f);
    const bool stereo = layout_.stereo;
    for (int k = 0; k < kBlock; k += 4)
    {
        F4 a = load(in_[0] + k) * v, b = load(in_[1] + k) * v;
        if (! stereo)
            a = b = (a + b) * half;
        if (boosted)
        {
            const F4 bend = vmin(vmax((v - splat(1.0f)) * splat(0.25f), splat(0.0f)), splat(1.0f));
            a = a + (soft4(a) - a) * bend;
            b = b + (soft4(b) - b) * bend;
        }
        store(l + k, a);
        store(r + k, b);
        v = v + dv;
    }
}

// The second module's feedback for the coarse characters: into a limiter, then a soft clipper.
CIRRUS_NOINLINE void Engine::feedbackSoft(float* l, float* r, const Ramp::Line& amount)
{
    const float most = wasDelay_ ? 1.5f : 3.0f;
    const float drive = controls.character == kWornTape ? 1.75f : 1.3f;
    alignas(16) float sl[kBlock], sr[kBlock];
    const F4 gain = splat(most / drive), d = splat(drive), df = splat(4.0f * amount.step);
    F4 f = ramp4(amount.at(1), amount.step);
    for (int k = 0; k < kBlock; k += 4)
    {
        const F4 g = f * gain;
        store(sl + k, load(l + k) + load(back_[0] + k) * g);
        store(sr + k, load(r + k) + load(back_[1] + k) * g);
        f = f + df;
    }
    feedbackLimiter_.process(sl, sr);
    f = ramp4(amount.at(1), amount.step);
    for (int k = 0; k < kBlock; k += 4)
    {
        const F4 a = load(l + k), b = load(r + k);
        store(l + k, a + (soft4(load(sl + k) * d) - a) * f);
        store(r + k, b + (soft4(load(sr + k) * d) - b) * f);
        f = f + df;
    }
}

// The same for the clean one: only a limiter.
CIRRUS_NOINLINE void Engine::feedbackLimit(float* l, float* r, const Ramp::Line& amount)
{
    const F4 most = splat(wasDelay_ ? 1.5f : 3.0f), da = splat(4.0f * amount.step);
    F4 a = ramp4(amount.at(1), amount.step);
    for (int k = 0; k < kBlock; k += 4)
    {
        const F4 g = a * a * most;
        store(l + k, load(l + k) + load(back_[0] + k) * g);
        store(r + k, load(r + k) + load(back_[1] + k) * g);
        a = a + da;
    }
    feedbackLimiter_.process(l, r);
}

void Engine::record(const float* l, const float* r)
{
    if (frozen_)
    {
        if (tailStored_ < kTailBlocks)
        {
            std::memcpy(tailKept_[0] + tailStored_ * kBlock, l, sizeof(float) * kBlock);
            std::memcpy(tailKept_[1] + tailStored_ * kBlock, r, sizeof(float) * kBlock);
            ++tailStored_;
        }
        return;
    }
    const Character character = static_cast<Character>(controls.character);
    if (tailBlend_ > 0)
    {
        // Recording goes on where it stopped: the sound that followed then fades into the sound of now.
        const int done = tailStored_ - tailBlend_;
        alignas(16) float x[2][kBlock];
        for (int k = 0; k < kBlock; ++k)
        {
            const float t =
                smoothStep(static_cast<float>(done * kBlock + k) / static_cast<float>(tailStored_ * kBlock));
            x[0][k] = crossfade(tailKept_[0][done * kBlock + k], l[k], t);
            x[1][k] = crossfade(tailKept_[1][done * kBlock + k], r[k], t);
        }
        tape_.write(x[0], x[1], character, 1.0f, 1.0f, listening_);
        --tailBlend_;
    }
    else if (joint_ > 0)
    {
        // A recording that was put there says nothing of what came after it: its last sound fades out, the new one in.
        alignas(16) float x[2][kBlock];
        const float step = 1.0f / static_cast<float>(kFadeIn * kBlock);
        float t = static_cast<float>((kFadeIn - joint_) * kBlock) * step;
        for (int k = 0; k < kBlock; ++k, t += step)
        {
            x[0][k] = crossfade(jointL_, l[k], t);
            x[1][k] = crossfade(jointR_, r[k], t);
        }
        tape_.write(x[0], x[1], character, 1.0f, 1.0f, listening_);
        --joint_;
    }
    else
    {
        if (tape_.recorded == 0)
            tape_.lead();
        const float from = opened_;
        opened_ = std::min(opened_ + opens_, 1.0f);
        tape_.write(l, r, character, from, opened_, listening_);
    }

    const int at = (tape_.head == 0 ? tape_.capacity() : tape_.head) - kBlock;
    const int column = static_cast<int>(static_cast<float>(at) * static_cast<float>(kOverview) / static_cast<float>(tape_.capacity()));
    if (column != column_)
        columnPeak_ = 0.0f;
    column_ = column;
    columnPeak_ = std::max(columnPeak_, peakOfBlock(l, r));
    if (column >= 0 && column < kOverview)
        view_.loudness[column].store(static_cast<uint8_t>(std::min(columnPeak_, 1.0f) * 255.0f), std::memory_order_relaxed);
}

// What the first module does to the sound after its players: diffusion, pitch and filters.
void Engine::afterFirst(int mode, float feedback)
{
    float* const l = back_[0];
    float* const r = back_[1];
    const float shape = clamp01(sShape_.walk(random_, pitchWalk_, 0, 1.0f, true));
    const float density = clamp01(now_.density + controls.toDensity * modValue_);
    const float diffusion = mode == kSwarm ? std::max((shape - 0.75f) * 4.0f, 0.0f) : density;
    diffuser_.process(l, r, mode == kSpectral ? 0.0f : diffusion);
    if (mode == kLoop)
    {
        float semitones = now_.pitch + (sPitch_.routed ? sPitch_.cv * sPitch_.amount : 0.0f);
        if (noteCount_ > 0)
            semitones += static_cast<float>(lastKey_ - rootKey());
        const float ratio = semitonesToRatio(clampf(semitones, -48.0f, 36.0f));
        const bool needed = ! frozen_ || looper_.synced();
        shifter_.process(l, r, ratio, sSize_.base, needed ? clamp01(100.0f * (std::fabs(ratio - 1.0f) - 0.001f)) : 0.0f, listening_);
    }
    if (mode == kLoop || mode == kStretch)
    {
        // SHAPE closes a low-pass to the left and opens a high-pass to the right. They move without a step.
        const float rate = 32000.0f / sampleRate_; // the corner frequencies of the module, in hertz
        const float lowTo = shape < 0.5f ? (shape - 0.5f) * 216.0f : 0.0f, highTo = shape < 0.5f ? -108.0f : (shape - 1.0f) * 216.0f;
        lowAt_ += clampf(lowTo - lowAt_, -kSweep, kSweep);
        highAt_ += clampf(highTo - highAt_, -kSweep, kSweep);
        if (lowAt_ < 0.0f || lowMix_ > 0.0f)
        {
            const float low = std::min(0.5f * semitonesToRatio(lowAt_), 0.499f);
            lowPass_[0].set(std::min(low * std::min(rate + (1.0f - rate) * (1.0f + lowAt_ * (1.0f / 108.0f)), 1.0f), 0.49f),
                            1.0f + 3.0f * (1.0f - feedback) * (0.5f - low));
            filterInOut<false>(lowPass_, l, r, lowMix_, lowAt_ < 0.0f ? 1.0f : 0.0f);
        }
        if (highAt_ > -108.0f || highMix_ > 0.0f)
        {
            highPass_[0].set(std::min(std::min(0.25f * semitonesToRatio(highAt_), 0.499f) * rate, 0.49f), 1.0f);
            filterInOut<true>(highPass_, l, r, highMix_, highAt_ > -108.0f ? 1.0f : 0.0f);
        }
    }
}

template <bool high> CIRRUS_NOINLINE void Engine::filterInOut(Svf (&filters)[2], float* l, float* r, float& mix, float target)
{
    const float from = mix;
    mix += clampf(target - mix, -0.25f, 0.25f);
    if (from >= 1.0f && mix >= 1.0f)
    {
        Svf::process<high>(filters, l, r, kBlock);
        return;
    }
    alignas(16) float x[2][kBlock];
    std::memcpy(x[0], l, sizeof x[0]);
    std::memcpy(x[1], r, sizeof x[1]);
    Svf::process<high>(filters, x[0], x[1], kBlock);
    crossBlocks(l, x[0], from, mix);
    crossBlocks(r, x[1], from, mix);
    if (mix <= 0.0f)
        for (Svf& f : filters)
            f.reset();
}

void Engine::block()
{
    smooth();
    freeze();
    change();

    const Controls& c = controls;
    float inputPeak = peakOfBlock(in_[0], in_[1]);
    if (! (inputPeak <= kLoudest))
    {
        mend(in_[0]);
        mend(in_[1]);
        inputPeak = peakOfBlock(in_[0], in_[1]);
    }
    quietIn_ = inputPeak > 1e-5f ? 0 : std::min(quietIn_ + 1, 1 << 24);
    listening_ = wavesOn_ ? ! voice_.silent() : static_cast<float>(quietIn_) * blockSeconds_ < kStillListens;
    unheard_ = inputPeak > kHeardInput ? 0 : std::min(unheard_ + 1, 1 << 24);

    // --- modulation ---
    {
        const double beat = song_.playing ? song_.beat : freeBeat_;
        const bool locked = c.modBeats > 0.0f && song_.playing;
        float phase = 0.0f;
        uint32_t cycle = 0;
        float cycles = c.modRate * blockSeconds_;
        if (c.modBeats > 0.0f)
        {
            cycles = static_cast<float>(song_.perFrame) * kBlock / c.modBeats;
            const double at = beat / static_cast<double>(c.modBeats);
            const int whole = static_cast<int>(at) - (at < 0.0 ? 1 : 0);
            phase = static_cast<float>(at - whole);
            cycle = static_cast<uint32_t>(whole);
        }
        modValue_ = modulator_.next(static_cast<ModShape>(c.modShape), cycles, locked, phase, cycle, inputPeak, random_);
    }
    const bool modulated = c.modShape != kModOff;
    sTime_ = {now_.time, now_.timeRnd, modValue_, modulated && c.toTime};
    sSize_ = {now_.size, now_.sizeRnd, modValue_, modulated && c.toSize};
    sShape_ = {now_.shape, now_.shapeRnd, modValue_, modulated && c.toShape};
    sPitch_ = {now_.pitch, now_.pitchRnd, modValue_ * 24.0f, modulated && c.toPitch};
    const float feedback = clamp01(now_.feedback + c.toFeedback * modValue_);
    const float mix = clamp01(now_.mix + c.toMix * modValue_);
    const float reverb = clamp01(now_.reverb + c.toReverb * modValue_);
    const float densityMod = c.toDensity * modValue_;

    // --- source ---
    // A source that sounds fades out before the other one comes in.
    const float sourceFrom = sourceLevel_;
    if (playsWaves() != wavesOn_)
    {
        const bool silent = first_ || (wavesOn_ ? voice_.silent() : quietIn_ > 4);
        if (silent || sourceLevel_ <= 0.0f)
        {
            wavesOn_ = ! wavesOn_;
            voice_.reset();
            noteLevel_ = waveLevel();
            hushed_ = hushed_ && (wavesOn_ || frozen_); // a live input needs no key to be heard again
            grains_.fadeAll({&tape_, frozen_, back_[0], back_[1]}, 0, 4 * kBlock);
            sourceLevel_ = first_ ? 1.0f : 0.25f;
        }
        else
            sourceLevel_ = std::max(sourceLevel_ - 0.25f, 0.0f);
    }
    else
        sourceLevel_ = std::min(sourceLevel_ + 0.25f, 1.0f);
    const bool deaf = deaf_;
    if (deaf)
        sourceLevel_ = 0.0f;
    deaf_ = false;
    const bool waves = wavesOn_;
    const bool synth = waves && mode_ == kGrain;
    alignas(16) float l[kBlock + kPad], r[kBlock + kPad];
    inputBlock(waves, l, r);
    if (sourceFrom < 1.0f || sourceLevel_ < 1.0f)
    {
        const float start = std::min(sourceFrom, sourceLevel_ > sourceFrom ? sourceLevel_ - 0.25f : 1.0f);
        const float slope = (sourceLevel_ - start) * (1.0f / kBlock);
        F4 g = ramp4(start + slope, slope);
        const F4 dg = splat(4.0f * slope);
        for (int k = 0; k < kBlock; k += 4)
        {
            store(l + k, load(l + k) * g);
            store(r + k, load(r + k) * g);
            g = g + dg;
        }
    }
    alignas(16) float voice[kBlock];
    if (synth)
        std::memcpy(voice, l, sizeof voice);

    // --- GRAIN crosses over to the delay when SIZE is all the way up ---
    const bool second = mode_ == kGrain || mode_ == kDelay;
    bool delaying = mode_ == kDelay;
    float crossingLevel = 1.0f;
    if (mode_ == kGrain && ! synth)
    {
        const float threshold = crossing_ > 0.0f ? kGrainSize : kDelaySize;
        crossing_ = clampf(crossing_ + (now_.size > threshold ? blockSeconds_ : -blockSeconds_), -kCrossing, kCrossing);
        delaying = crossing_ > 0.0f;
        crossingLevel = smoothStep(std::min(std::fabs(crossing_) / kCrossingFade, 1.0f));
    }
    if (delaying != wasDelay_)
    {
        wasDelay_ = delaying;
        if (delaying)
            delay_.reset();
        grains_.reset();
    }

    // --- feedback, then onto the tape ---
    const Ramp::Line fed = feedback_.to(second ? feedback : feedback * (1.0f - freezeLevel_));
    if (! synth)
    {
        const bool rough = c.character != kClean;
        if (second)
        {
            if (rough)
            {
                lowPasses(back_[0], back_[1], darkL_, darkR_, darkening_[c.character]);
            }
            Svf::process<true>(dcBlock_, back_[0], back_[1], kBlock);
            if (! frozen_)
            {
                if (rough)
                    feedbackSoft(l, r, fed);
                else
                    feedbackLimit(l, r, fed);
            }
        }
        else
        {
            if (feedback_.now > 0.0f || fed.from > 0.0f)
            {
                feedbackFilter_[0].set((20.0f + 100.0f * feedback * feedback) / sampleRate_, 1.0f);
                Svf::process<true>(feedbackFilter_, back_[0], back_[1], kBlock);
                const F4 dg = splat(4.0f * fed.step), louder = splat(1.4f);
                float* const x[2] = {l, r};
                for (int s = 0; s < 2; ++s)
                {
                    F4 g = ramp4(fed.at(1), fed.step);
                    for (int k = 0; k < kBlock; k += 4)
                    {
                        const F4 v = load(x[s] + k);
                        store(x[s] + k, v + (soft4(v + load(back_[s] + k) * (g * louder)) - v) * g);
                        g = g + dg;
                    }
                }
            }
        }
    }
    if (hushed_ && ! frozen_)
    {
        tape_.forget(); // the silence after a choke is not kept, or the next note would have to wait until it has gone by
        opened_ = 1.0f; // and that note keeps its attack
    }
    record(l, r);

    // --- when things start ---
    alignas(4) uint8_t seeds[kBlock];
    const bool byGrains = mode_ == kGrain && ! delaying;
    const bool gated = synth && (frozen_ || wavesNeedNotes());
    bool anyHand = false;
    for (int k = 0; k < kBlock; ++k)
        anyHand |= (hand_[k] & kSeedStart) != 0;
    if (c.trigger == kClock)
    {
        for (int k = 0; k < kBlock; ++k)
            seeds[k] = gated && ! (hand_[k] & kSeedHeld) ? 0 : ticks_[k];
        // SEED and notes are heard at once, not only at the next tick. Echoes and loops keep to the song.
        const int byHand = byGrains ? kSeedNow : mode_ == kDelay || mode_ == kLoop || delaying ? 0 : kSeedStart | kSeedHeld;
        if (anyHand && byHand != 0)
            for (int k = 0; k < kBlock; ++k)
                if (hand_[k] & kSeedStart)
                    seeds[k] = static_cast<uint8_t>(seeds[k] | byHand);
    }
    else if (c.trigger == kHand || gated || ! second)
        std::memcpy(seeds, hand_, sizeof seeds);
    else
        for (int k = 0; k < kBlock; ++k)
            seeds[k] = static_cast<uint8_t>(kSeedHeld | (hand_[k] & kSeedStart));

    float semitones[kNotes], levels[kNotes];
    const int held = notesNow(semitones, levels);
    const float lastNote = held > 0 ? static_cast<float>(lastKey_ - rootKey()) : 0.0f;

    // --- the players ---
    std::memset(back_, 0, sizeof back_);
    float* const bl = back_[0];
    float* const br = back_[1];
    Triggers starts;
    const GrainPool::Context context = {&tape_, frozen_, bl, br};
    const float fmAmount = clamp01(20.0f * (std::fabs(now_.density - 0.5f) - 0.225f));
    const float linearFm = (1.0f - fmAmount) * densityMod, expoFm = fmAmount * densityMod;
    const auto evenOut = [&](float gain) {
        const Ramp::Line even = cloud_.to(gain);
        F4 g = ramp4(even.at(1), even.step);
        const F4 dg = splat(4.0f * even.step);
        for (int k = 0; k < kBlock; k += 4)
        {
            store(bl + k, load(bl + k) * g);
            store(br + k, load(br + k) * g);
            g = g + dg;
        }
    };
    if (second && ! delaying)
    {
        generator_.render(static_cast<TriggerSource>(c.trigger), seeds, now_.density, linearFm, expoFm, random_, starts);
        static constexpr int kCrush[kCharacters] = {16, 7, 6, 4};
        GrainPool::Shape s = {&sTime_, &sSize_, &sShape_, &sPitch_, now_.spread, c.single, synth && ! frozen_, now_.wave,
                              c.bank, kCrush[c.character], semitones, levels, held};
        float after = 0.0f;
        if (synth && held == 0 && noteSeen_)
        {
            // Grains after the last note keep its pitch.
            after = static_cast<float>(lastKey_ - rootKey());
            levels[0] = noteLevel_;
            s.notes = &after;
            s.noteCount = 1;
        }
        // FREEZE holds the wave grains that sound. Notes after that play from what was recorded of the waves.
        const bool fromTape = tape_.recorded > 0 && (! synth || tapeNotes_);
        int last = 0;
        if (! s.waves && ! fromTape)
            starts.count = 0;
        else
            for (int i = 0; i < starts.count; ++i)
            {
                grains_.pass(starts.at[i].frame - last);
                last = starts.at[i].frame;
                grains_.startShaped(context, starts.at[i], s, random_);
            }
        grains_.pass(kBlock - last);
        grains_.play(context);
        grains_.endBlock(false);
        evenOut(grains_.evenGain());
    }
    else if (delaying)
    {
        const float pitch = sPitch_.walk(random_, pitchWalk_, kBlock, 24.0f, false) + lastNote;
        const float bandwidth = clamp01(0.5f * (1.0f + now_.sizeRnd) + (sSize_.routed ? 0.5f * modValue_ : 0.0f));
        delay_.render(tape_,
                      {static_cast<TriggerSource>(c.trigger), seeds, now_.density, linearFm, expoFm, &sTime_, &sShape_,
                       semitonesToRatio(clampf(pitch, -48.0f, 48.0f)), bandwidth, frozen_},
                      random_, bl, br, starts);
    }
    else
    {
        const float time = sTime_.walk(random_, pitchWalk_, kBlock, 1.0f, true);
        const float size = clamp01(now_.size + (sSize_.routed ? now_.sizeRnd * modValue_ : 0.0f));
        const float pitch = now_.pitch + (sPitch_.routed ? sPitch_.cv * sPitch_.amount : 0.0f);
        const float density = clamp01(now_.density + densityMod);
        int first = -1;
        for (int k = kBlock - 1; k >= 0; --k)
            if (seeds[k] & kSeedStart)
                first = k;
        if (mode_ == kSwarm)
        {
            const bool regular = density < 0.5f;
            const float overlap = clamp01(regular ? (0.47f - density) * 2.12f : (density - 0.53f) * 2.12f);
            const float shape = sShape_.walk(random_, pitchWalk_, 0, 1.0f, true);
            if (tape_.recorded > 0)
                grains_.cloud(context, {time, size, pitch, overlap, shape < 0.75f ? shape * 1.3333f : 1.0f, now_.spread, regular,
                                        first >= 0, std::max(first, 0), semitones, levels, held}, random_, starts);
            grains_.play(context);
            grains_.endBlock(true);
            evenOut(grains_.cloudGain());
        }
        else if (mode_ == kStretch)
        {
            stretcher_.render(tape_, frozen_, time, size, pitch + lastNote, seeds, bl, br);
            if (first >= 0)
                starts.add(first, 0.0f, 1.0f);
        }
        else if (mode_ == kLoop)
        {
            sSize_.base = size;
            if (tape_.recorded > 1024)
                looper_.render(tape_, frozen_, c.trigger == kClock, time, size, semitonesToRatio(clampf(pitch + lastNote, -48.0f, 36.0f)), seeds, bl, br, starts);
        }
        else
        {
            bool glitch = seedHeld_ || glitchAsked_; // SEED and ticks; notes only play
            for (int k = 0; k < kBlock && c.trigger == kClock; ++k)
                glitch |= ticks_[k] != 0;
            const float shape = sShape_.walk(random_, pitchWalk_, 0, 1.0f, true);
            // Frozen from the first moment there would be nothing to hear, so it listens for two windows first.
            texturesFilled_ = std::min(texturesFilled_ + 1, 1 << 16);
            const bool still = frozen_ && texturesFilled_ > 2 * Spectral::kSize / kBlock;
            spectral_.process(l, r, {time, size, pitch + lastNote, density, shape, still, glitch, layout_.stereo}, bl, br);
            if (first >= 0)
                starts.add(first, 0.0f, 1.0f);
        }
        afterFirst(mode_, feedback);
    }
    glitchAsked_ = false;

    // --- levels ---
    const float level = duck_ * crossingLevel * (synth ? 1.0f : kWetGain[delaying ? static_cast<int>(kDelay) : mode_]);
    const float wetTarget = mix * (2.0f - mix) * level;
    const Levels v = mixLevels(mode_, mix, reverb, feedback, waves);
    const Ramp::Line w = wet_.to(wetTarget);
    float* const ol = out_[0];
    float* const orr = out_[1];
    {
        F4 g = ramp4(w.at(1), w.step);
        const F4 dg = splat(4.0f * w.step);
        for (int k = 0; k < kBlock; k += 4)
        {
            store(ol + k, load(bl + k) * g);
            store(orr + k, load(br + k) * g);
            g = g + dg;
        }
    }
    const Ramp::Line spoken = voiceLevel_.to(synth ? 0.5f * v.heard * duck_ : 0.0f);
    if (synth)
    {
        F4 g = ramp4(spoken.at(1), spoken.step);
        const F4 dg = splat(4.0f * spoken.step);
        for (int k = 0; k < kBlock; k += 4)
        {
            const F4 x = load(voice + k) * g;
            store(ol + k, load(ol + k) + x);
            store(orr + k, load(orr + k) + x);
            g = g + dg;
        }
    }
    machine_.process(ol, orr, c.character == kWornTape ? 1.0f : 0.0f, random_);
    wetLimiter_.process(ol, orr);
    if (peakOfBlock(ol, orr) > 1.0f)
        bendPeaks(ol, orr);

    // --- reverb: of everything that is heard, the dry sound included ---
    const Ramp::Line heard = heard_.to(waves || deaf ? 0.0f : v.heard), direct = direct_.to(v.direct);
    if (v.send > 0.0f || ! reverb_.sleeping())
    {
        alignas(16) float xl[kBlock], xr[kBlock], el[kBlock], er[kBlock];
        F4 d = ramp4(heard.at(1), heard.step), g = ramp4(direct.at(1), direct.step);
        const F4 dd = splat(4.0f * heard.step), dg = splat(4.0f * direct.step);
        for (int k = 0; k < kBlock; k += 4)
        {
            store(xl + k, load(ol + k) + load(in_[0] + k) * d);
            store(xr + k, load(orr + k) + load(in_[1] + k) * d);
            d = d + dd;
        }
        const float gain = 0.2f * (1.0f - 0.333f * v.time);
        const float s1 = v.send * (2.0f - v.send);
        reverb_.process(xl, xr, s1 * (2.0f - s1) * gain, v.time, v.tone, el, er);
        const Ramp::Line back = room_.to(0.4f / gain);
        F4 e = ramp4(back.at(1), back.step);
        const F4 de = splat(4.0f * back.step);
        for (int k = 0; k < kBlock; k += 4)
        {
            store(ol + k, load(ol + k) * g + load(el + k) * e);
            store(orr + k, load(orr + k) * g + load(er + k) * e);
            g = g + dg;
            e = e + de;
        }
        if (peakOfBlock(ol, orr) > 1.0f)
            bendPeaks(ol, orr); // low sounds build up in the reverb
    }
    dryLine_ = dry_.to(v.dry);

    // --- R OUT: TRIGGER ---
    monoLine_ = mono_.to(c.triggerOut ? 1.0f : 0.0f);
    if (monoLine_.from > 0.0f || monoLine_.step != 0.0f)
    {
        int next = 0;
        for (int k = 0; k < kBlock; ++k, ++pulseGap_)
        {
            if (next < starts.count && k == starts.at[next].frame)
            {
                while (next < starts.count && starts.at[next].frame == k)
                    ++next;
                pulse_ = std::min(static_cast<int>(0.01f * sampleRate_), std::max(pulseGap_ / 2, 1));
                pulseGap_ = 0;
            }
            const float m = monoLine_.at(k + 1), a = ol[k], b = orr[k];
            ol[k] = a + (0.5f * (a + b) - a) * m;
            orr[k] = b - b * m + (pulse_ > 0 ? 0.8f * m : 0.0f);
            pulse_ -= pulse_ > 0;
        }
        pulseGap_ = std::min(pulseGap_, 1 << 24);
    }
    if (fallen_ < kFall) // the end of what a choke cut off
    {
        for (int k = 0; k < kBlock; ++k)
        {
            const float g = smoothStep(std::max(1.0f - static_cast<float>(fallen_ + 1 + k) * (1.0f / kFall), 0.0f));
            ol[k] += fall_[0] * g;
            orr[k] += fall_[1] * g;
        }
        fallen_ += kBlock;
    }

    const float outputPeak = peakOfBlock(ol, orr);
    // With MIX all the way down, echoes still go round and may be turned up again.
    quietOut_ = outputPeak > 1e-5f || anyHand || peakOfBlock(bl, br) > 1e-5f ? 0 : std::min(quietOut_ + 1, 1 << 24);
    if (starts.count > 0)
        view_.starts.fetch_add(static_cast<uint32_t>(starts.count), std::memory_order_relaxed);
    publish(false);
    // The picture takes 16 blocks, a part in each, and only while somebody looks.
    if (watched || showed_)
    {
        show(showPart_, watched);
        showPart_ = (showPart_ + 1) % kShowParts;
        showed_ = watched || showPart_ != 0;
    }
    auto falling = [](std::atomic<uint8_t>& v, float peak) {
        const int x = static_cast<int>(std::min(peak, 1.0f) * 255.0f), old = v.load(std::memory_order_relaxed);
        v.store(static_cast<uint8_t>(std::max(x, old - 1)), std::memory_order_relaxed);
    };
    falling(view_.input, inputPeak);
    falling(view_.output, outputPeak);
    first_ = false;
}

// ---------------------------------------------------------------- rest

bool Engine::nothingLeft() const
{
    if (frozen_ || quietOut_ == 0 || standbyState_.load(std::memory_order_relaxed) != kFreeBuffer)
        return false;
    if (wavesOn_ && ! (wavesNeedNotes() && noteCount_ == 0))
        return false;
    if (controls.triggerOut || noteCount_ > 0 || seedHeld_)
        return false;
    // The tape holds nothing but silence, and nothing has come out for as long as it could.
    const int whole = tape_.capacity() / kBlock + 64;
    return quietIn_ > whole && quietOut_ > whole;
}

uint32_t Engine::tail() const
{
    if (frozen_ || wavesOn_)
        return UINT32_MAX;
    return static_cast<uint32_t>(2 * tape_.capacity()) + static_cast<uint32_t>(5.0f * sampleRate_);
}

// ---------------------------------------------------------------- the picture

void Engine::publish(bool layoutToo)
{
    if (layoutToo)
    {
        seenData_.store(tape_.data, std::memory_order_relaxed);
        seenWords_.store(tape_.words, std::memory_order_relaxed);
        seenStereo_.store(tape_.stereo, std::memory_order_relaxed);
    }
    seenMode_.store(mode_, std::memory_order_relaxed);
    seenCharacter_.store(layout_.character, std::memory_order_relaxed);
    seenLength_.store(layout_.length, std::memory_order_relaxed);
    seenFrozen_.store(frozen_, std::memory_order_relaxed);
    const uint32_t waves = wavesOn_ ? 1 + static_cast<uint32_t>(frozen_ ? frozenKey_ : wavesKey()) : 0u;
    seenWaves_.store(static_cast<uint8_t>(waves), std::memory_order_relaxed);
    seenRecorded_.store(tape_.recorded, std::memory_order_release);
    seenHead_.store(tape_.head, std::memory_order_release);
    // Which mode plays the tape makes no other recording of it. SPECTRAL adds its own memory.
    const uint32_t now = waves | static_cast<uint32_t>((mode_ == kSpectral ? 1 : 0) | layout_.character << 4 | layout_.length << 8 | (tape_.stereo ? 1 << 12 : 0)) << 8;
    if (! frozen_ || now != published_ || (mode_ == kSpectral && spectral_.listens()))
        written_.fetch_add(1, std::memory_order_release);
    published_ = now;
}

void Engine::show(int part, bool on)
{
    // The first and the last of this part's share of n things.
    auto from = [part](int n) { return part * n / kShowParts; };
    auto to = [part](int n) { return (part + 1) * n / kShowParts; };
    const bool grains = (mode_ == kGrain && ! wasDelay_) || mode_ == kSwarm, spectral = mode_ == kSpectral;
    if (grains || spectral || ! on)
        for (int i = from(kPlaces); i < to(kPlaces); ++i)
        {
            const float place = grains && on ? grains_.place(tape_, i) : -1.0f;
            view_.level[i].store(place < 0.0f ? 0 : static_cast<uint8_t>(clamp01(grains_.level(i)) * 255.0f), std::memory_order_relaxed);
            if (place >= 0.0f)
                view_.place[i].store(static_cast<uint16_t>(clamp01(place) * 65535.0f), std::memory_order_relaxed);
        }
    if (spectral || ! on)
    {
        // Loudest partial of each of 128 bands, evenly spaced by ear from 40 Hz to the top.
        const float* const x = spectral_.levels();
        for (int i = from(kOverview); i < to(kOverview); ++i)
        {
            const int first = bands_[i], end = bands_[i + 1];
            float m = 0.0f;
            for (int b = first; on && b <= std::max(end - 1, first); b += 1 + (end - first) / 12)
                m = std::max(m, x[b]);
            // A full-scale sine is about 1,250 high: -72 dB .. 0 dB.
            uint32_t bits;
            std::memcpy(&bits, &m, sizeof bits);
            const float octaves = static_cast<float>(static_cast<int32_t>(bits) - 0x3f800000) * (1.0f / 8388608.0f);
            view_.spectrum[i].store(static_cast<uint8_t>(clamp01((octaves + 1.7f) * (1.0f / 12.0f)) * 255.0f), std::memory_order_relaxed);
        }
    }
    if (part != 0 || ! on)
        return;
    const float size = static_cast<float>(std::max(tape_.capacity(), 1));
    view_.head.store(static_cast<uint16_t>(static_cast<float>(tape_.head) / size * 65535.0f), std::memory_order_relaxed);
    view_.recorded.store(static_cast<uint16_t>(static_cast<float>(tape_.recorded) / size * 65535.0f),
                         std::memory_order_relaxed);
    view_.flags.store(static_cast<uint8_t>((frozen_ ? 1 : 0) | (wavesOn_ ? 2 : 0) | (controls.autoGain && gain_.learning() ? 4 : 0)
                                           | (wasDelay_ ? 8 : 0) | (noteCount_ > 0 ? 16 : 0)),
                      std::memory_order_relaxed);
    view_.gain.store(static_cast<uint16_t>(std::min((controls.autoGain ? gain_.gain() : controls.gain) * 100.0f, 65535.0f)),
                     std::memory_order_relaxed);
    view_.modulator.store(static_cast<int16_t>(modValue_ * 1000.0f), std::memory_order_relaxed);

    if (grains || spectral)
        return;
    float place[kPlaces], level[kPlaces];
    const int n = wasDelay_          ? delay_.places(tape_, frozen_, place, level)
                  : mode_ == kLoop   ? looper_.places(tape_, place, level)
                                     : stretcher_.places(tape_, place, level);
    for (int i = 0; i < kPlaces; ++i)
    {
        view_.level[i].store(i < n ? static_cast<uint8_t>(clamp01(level[i]) * 255.0f) : 0, std::memory_order_relaxed);
        if (i < n && place[i] >= 0.0f)
            view_.place[i].store(static_cast<uint16_t>(clamp01(place[i]) * 65535.0f), std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------- recordings

namespace
{
// The seven textures of each side and how fast their partials turn, one after the other.
constexpr size_t kTextureBytes = 2 * (static_cast<size_t>(Spectral::kTextures) * Spectral::kHalf * sizeof(float) + Spectral::kHalf * sizeof(uint16_t));

// Copies words one by one. The spectrum that sounds goes on changing while it is read, also for the last frame after
// FREEZE: then some partials are one frame older than others, which nobody hears, and Engine::recording() moves, so what is
// kept is read again. Hence no complaint from the thread sanitizer.
__attribute__((no_sanitize("thread"), noinline)) void copyWords(uint8_t* to, const void* from, size_t bytes)
{
    const auto* const words = static_cast<const uint32_t*>(from);
    for (size_t i = 0; i < bytes / sizeof(uint32_t); ++i)
    {
        const uint32_t w = __atomic_load_n(words + i, __ATOMIC_RELAXED);
        std::memcpy(to + i * sizeof w, &w, sizeof w);
    }
}

constexpr uint32_t kNoneBlank[2] = {0, 0};

void packTextures(Recording& to, const float* const textures[2], const uint16_t* const turns[2], const uint32_t blank[2])
{
    const size_t levels = static_cast<size_t>(Spectral::textureFloats()) * sizeof(float);
    const size_t steps = Spectral::kHalf * sizeof(uint16_t);
    to.textures.resize(2 * (levels + steps));
    uint8_t* p = to.textures.data();
    for (int i = 0; i < 2; ++i)
    {
        copyWords(p, textures[i], levels);
        for (int t = 0; t < Spectral::kTextures; ++t)
            if (blank[i] >> t & 1)
                std::memset(p + static_cast<size_t>(t) * levels / Spectral::kTextures, 0, levels / Spectral::kTextures);
        copyWords(p + levels, turns[i], steps);
        if (blank[i] == Spectral::kAllBlank)
            std::memset(p + levels, 0, steps);
        p += levels + steps;
    }
}

// A recording made at another sample rate, played at this one: the spline is read at the new places, and the weights of
// a spline through what was read are kept.
std::vector<int16_t> resampled(const Recording& from, float rate, int* frames)
{
    const int channels = from.stereo ? 2 : 1;
    const double step = static_cast<double>(from.sampleRate) / static_cast<double>(rate);
    const int have = std::min(from.frames, static_cast<int>(from.audio.size()) / channels);
    const int n = static_cast<int>(have / step);
    std::vector<int16_t> out(static_cast<size_t>(n) * static_cast<size_t>(channels));
    std::vector<float> sound(static_cast<size_t>(n) + 8);
    for (int c = 0; c < channels; ++c)
    {
        for (int i = 0; i < n; ++i)
        {
            const double at = i * step;
            const int k = static_cast<int>(at);
            const auto x = static_cast<float>(at - k);
            auto word = [&](int j) {
                return static_cast<float>(from.audio[static_cast<size_t>(std::min(std::max(k + j, 0), have - 1) * channels + c)]);
            };
            const float y = 1.0f - x;
            sound[static_cast<size_t>(i) + 4] = (y * y * y * word(-1) + (4.0f + 3.0f * x * x * (x - 2.0f)) * word(0)
                                                 + (4.0f + 3.0f * y * y * (y - 2.0f)) * word(1) + x * x * x * word(2))
                                                * (1.0f / 6.0f);
        }
        for (size_t i = 0; i < 4 && n > 0; ++i)
        {
            sound[i] = sound[4];
            sound[static_cast<size_t>(n) + 4 + i] = sound[static_cast<size_t>(n) + 3];
        }
        for (int i = 0; i < n; ++i)
        {
            const float* const s = &sound[static_cast<size_t>(i) + 4];
            float y = s[0] * kSplineWeight[0];
            for (int k = 1; k < 5; ++k)
                y += (s[-k] + s[k]) * kSplineWeight[k];
            out[static_cast<size_t>(i * channels + c)] = static_cast<int16_t>(std::lround(std::min(std::max(y, -32768.0f), 32767.0f)));
        }
    }
    *frames = n;
    return out;
}
} // namespace

bool Engine::recalled(uint32_t at) const
{
    return standbyState_.load(std::memory_order_acquire) == kReady ||
           (recalls_ > 0 && arrived_.load(std::memory_order_acquire) == recalls_ && arrivedAt_.load(std::memory_order_relaxed) + recalls_ == at);
}

int Engine::recordedMode(bool& known) const
{
    known = standbyState_.load(std::memory_order_acquire) == kFreeBuffer;
    return seenMode_.load(std::memory_order_relaxed);
}

bool Engine::capture(Recording& to) const
{
    if (! memory_)
        return false;
    to = Recording();
    to.sampleRate = sampleRate_;
    // A recording that waits to be put on the tape is what the player asked for last.
    const uint32_t waiting = generation_.load(std::memory_order_acquire);
    if (! (waiting & 1) && standbyState_.load(std::memory_order_acquire) == kReady)
    {
        const Layout& l = standby_.layout;
        to.mode = static_cast<uint8_t>(standby_.mode);
        to.character = static_cast<uint8_t>(l.character);
        to.length = static_cast<uint8_t>(l.length);
        to.stereo = l.stereo;
        to.waves = standby_.waves;
        to.frames = standby_.recorded;
        to.audio.assign(pendingData_, pendingData_ + static_cast<size_t>(standby_.recorded) * (l.stereo ? 2 : 1));
        if (standby_.textures)
            packTextures(to, pendingTextures_, pendingTurns_, kNoneBlank);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (generation_.load(std::memory_order_relaxed) == waiting)
            return true;
        to.textures.clear(); // it has just been put there
    }
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        if (attempt > 0) // the audio thread is changing the tape: let it finish
        {
            const timespec pause = {0, 1000000};
            nanosleep(&pause, nullptr);
        }
        const uint32_t before = generation_.load(std::memory_order_acquire);
        if (before & 1)
            continue;
        const int mode = seenMode_.load(std::memory_order_relaxed);
        to.mode = static_cast<uint8_t>(mode);
        to.character = static_cast<uint8_t>(seenCharacter_.load(std::memory_order_relaxed));
        to.length = static_cast<uint8_t>(seenLength_.load(std::memory_order_relaxed));
        to.stereo = seenStereo_.load(std::memory_order_relaxed);
        to.waves = seenWaves_.load(std::memory_order_relaxed);
        if (mode == kSpectral)
        {
            const float* const textures[2] = {spectral_.textures(0), spectral_.textures(1)};
            const uint16_t* const turns[2] = {spectral_.turns(0), spectral_.turns(1)};
            const uint32_t blank[2] = {spectral_.blank(0), spectral_.blank(1)}; // read before the textures
            packTextures(to, textures, turns, blank);
        }
        {
            const int channels = to.stereo ? 2 : 1;
            const int capacity = seenWords_.load(std::memory_order_relaxed) / channels;
            int recorded = seenRecorded_.load(std::memory_order_acquire);
            const int head = seenHead_.load(std::memory_order_acquire);
            // The oldest sound is about to be recorded over: leave a margin, so that the copy stays ahead of it.
            if (! seenFrozen_.load(std::memory_order_relaxed))
                recorded = std::min(recorded, capacity - kMargin);
            recorded = std::max(recorded & ~(kBlock - 1), 0);
            const int16_t* const data = seenData_.load(std::memory_order_relaxed);
            to.audio.resize(static_cast<size_t>(recorded) * static_cast<size_t>(channels));
            int from = head - recorded;
            if (from < 0)
                from += capacity;
            const int first = std::min(recorded, capacity - from);
            const size_t words = static_cast<size_t>(channels);
            if (recorded > 0)
            {
                std::memcpy(to.audio.data(), data + static_cast<size_t>(from) * words, static_cast<size_t>(first) * words * sizeof(int16_t));
                std::memcpy(to.audio.data() + static_cast<size_t>(first) * words, data,
                            static_cast<size_t>(recorded - first) * words * sizeof(int16_t));
            }
            to.frames = recorded;
            std::atomic_thread_fence(std::memory_order_acquire);
            int since = seenHead_.load(std::memory_order_relaxed) - head;
            if (since < 0)
                since += capacity;
            if (since + 2 * kBlock > capacity - recorded && since > 0)
                continue; // it was overtaken all the same
        }
        if (generation_.load(std::memory_order_relaxed) == before)
            return true;
    }
    to.audio.clear();
    to.textures.clear();
    to.frames = 0;
    return false;
}

void Engine::cancelRecall()
{
    ++recalls_;
    uint32_t expected = kReady;
    standbyState_.compare_exchange_strong(expected, kFreeBuffer, std::memory_order_acq_rel);
}

bool Engine::recall(const Recording& from)
{
    if (! memory_ || from.empty())
        return false;
    ++recalls_;
    // Takes the spare buffer back if the audio thread has not used it yet.
    for (;;)
    {
        uint32_t expected = kReady;
        if (standbyState_.compare_exchange_strong(expected, kFreeBuffer, std::memory_order_acq_rel) || expected == kFreeBuffer)
            break;
    }
    standby_ = Standby();
    standby_.number = recalls_;
    standby_.mode = from.mode < kModes ? from.mode : static_cast<int>(kGrain);
    standby_.textures = from.textures.size() == kTextureBytes;
    standby_.waves = from.waves;
    if (standby_.textures)
    {
        const size_t levels = static_cast<size_t>(Spectral::textureFloats()) * sizeof(float);
        const size_t steps = Spectral::kHalf * sizeof(uint16_t);
        const uint8_t* p = from.textures.data();
        for (int i = 0; i < 2; ++i)
        {
            std::memcpy(standbyTextures_[i], p, levels);
            std::memcpy(standbyTurns_[i], p + levels, steps);
            for (int k = 0; k < Spectral::textureFloats(); ++k) // a damaged file must not make noise that never ends
                if (! (standbyTextures_[i][k] >= 0.0f && standbyTextures_[i][k] < 1e5f))
                    standbyTextures_[i][k] = 0.0f;
            p += levels + steps;
            pendingTextures_[i] = standbyTextures_[i];
            pendingTurns_[i] = standbyTurns_[i];
        }
    }
    {
        const int channels = from.stereo ? 2 : 1;
        Controls c;
        c.character = std::min<int>(from.character, kCharacters - 1);
        c.length = std::min<int>(from.length, kBufferLengths - 1);
        static constexpr float kByCharacter[kCharacters] = {4.0f, 8.0f, 10.7f, 16.0f};
        static constexpr float kFixed[kBufferLengths] = {0.0f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
        const float seconds = c.length == kAutoLength ? kByCharacter[c.character] : kFixed[c.length];
        standby_.layout.words = std::min(static_cast<int>(seconds * sampleRate_) * 2 & ~(4 * kBlock - 1), most_);
        standby_.layout.stereo = from.stereo;
        standby_.layout.character = c.character;
        standby_.layout.length = c.length;
        const int capacity = standby_.layout.words / channels;
        int frames = std::min(from.frames, static_cast<int>(from.audio.size()) / channels);
        const int16_t* audio = from.audio.data();
        std::vector<int16_t> converted;
        if (std::fabs(from.sampleRate - sampleRate_) > 0.5f && from.sampleRate > 0.0f)
        {
            converted = resampled(from, sampleRate_, &frames);
            audio = converted.data();
        }
        const int skip = std::max(frames - capacity, 0);
        frames = (frames - skip) & ~(kBlock - 1);
        spare_.words = standby_.layout.words;
        spare_.stereo = from.stereo;
        std::memset(spare_.data, 0, Tape::wordsNeeded(spare_.words) * sizeof(int16_t));
        std::memcpy(spare_.data, audio + skip * channels,
                    static_cast<size_t>(frames) * static_cast<size_t>(channels) * sizeof(int16_t));
        std::memcpy(spare_.data + spare_.words, spare_.data, sizeof(int16_t) * static_cast<size_t>(Tape::kGuard * channels));
        spare_.recorded = frames;
        spare_.rebuild();
        standby_.recorded = frames;
        pendingData_ = spare_.data;
        // The picture of the new recording
        const int columns = capacity / kOverview;
        for (int i = 0; i < kOverview; ++i)
        {
            int peak = 0;
            for (int k = 0; k < 24; ++k)
            {
                const int f = i * columns + k * (columns / 24);
                if (f < frames)
                    peak = std::max(peak, std::abs(static_cast<int>(spare_.data[f * channels])));
            }
            standby_.loudness[i] = static_cast<uint8_t>(std::min(peak >> 6, 255));
        }
    }
    standbyState_.store(kReady, std::memory_order_release);
    return true;
}

} // namespace cirrus
