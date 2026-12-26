// SPDX-License-Identifier: MIT
//
// The whole effect: input, feedback, recording, one of six ways of playing the recording, and what comes after.
//
// Threads: init, capture, recall and the read-only queries for the screen belong to the main thread; everything else to
// the audio thread. Nothing here allocates after init except capture() and recall(), which the main thread calls.
#pragma once

#include "delay.h"
#include "fx.h"
#include "grains.h"
#include "players.h"
#include "source.h"
#include "spectral.h"

#include <atomic>
#include <memory>
#include <vector>

namespace cirrus
{

enum Mode
{
    kGrain,
    kDelay,
    kSwarm,
    kStretch,
    kLoop,
    kSpectral,
    kModes
};
enum Source
{
    kAudio,
    kAuto, // the track when it has an audio input, otherwise waves played by notes
    kWavesOnly,
    kSources
};
enum BufferLength
{
    kAutoLength, // by character
    kSeconds1,
    kSeconds2,
    kSeconds4,
    kSeconds8,
    kSeconds16,
    kBufferLengths
};

struct Controls
{
    int mode = kGrain;
    float time = 0.25f, size = 0.7f, pitch = 0.0f, density = 0.65f, shape = 0.6f, feedback = 0.0f, mix = 0.5f, reverb = 0.0f;
    bool freeze = false;
    float timeRnd = 0.0f, sizeRnd = 0.0f, shapeRnd = 0.0f, pitchRnd = 0.0f, spread = 0.0f; // the knobs, -1 .. 1
    bool single = false;
    int trigger = kFree;
    float division = 0.5f; // beats between clock ticks
    int character = kClean, length = kAutoLength;
    bool mono = false;
    bool autoGain = false;
    float gain = 1.0f;
    int source = kAudio, bank = 0;
    float wave = 0.0f;
    bool triggerOut = false;
    int modShape = kModOff;
    float modRate = 1.0f;     // Hz
    float modBeats = 0.0f;    // period in beats, 0: free
    bool toTime = false, toSize = false, toShape = false, toPitch = false;
    float toDensity = 0.0f, toFeedback = 0.0f, toMix = 0.0f, toReverb = 0.0f;
};

// Where the input comes from, as far as the host says. An instrument track may have a live input with nothing on it.
enum Route
{
    kRouteUnknown,
    kRouteTrack,
    kRouteInstrument
};

// A recording kept outside the engine: a memory slot, or the frozen buffer in a saved project.
struct Recording
{
    static constexpr size_t kTextureBytes = 2 * (Spectral::textureFloats() * sizeof(float) + Spectral::kHalf * sizeof(uint16_t));
    uint8_t mode = kGrain;
    uint8_t character = kClean, length = kAutoLength; // when it was made: how long the tape is
    bool stereo = true;
    uint8_t waves = 0; // 0: made from the input. Else made with the built-in waves, at key waves - 1
    float sampleRate = 44100.0f;
    int frames = 0;                // of the tape, oldest first
    std::vector<int16_t> audio;    // the tape
    std::vector<uint8_t> textures; // for SPECTRAL its textures and phase steps too
    bool empty() const { return audio.empty() && textures.empty(); }
};

class Engine
{
public:
    static constexpr float kLongest = 16.0f; // seconds, stereo
    static constexpr int kOverview = 128;    // columns in the picture of the tape
    static constexpr int kPlaces = 40;
    static constexpr int kNotes = 8;

    bool init(double sampleRate); // [main] false when there is not enough memory
    void reset();                 // [audio] silence, and an empty tape

    Controls controls; // read at the start of each block of 32

    struct Song
    {
        double beat = 0.0, perFrame = 0.0; // at the first frame of the next process()
        bool playing = false;
        bool moves = false; // it plays, though the host may not say where it is
    };
    void song(const Song& s) { song_ = s; }

    // At the frame that process() comes to next.
    void noteOn(int key, float velocity);
    void noteOff(int key);
    void notesOff();
    // Everything stops within three milliseconds. With the song stopped nothing sounds after that until a note, SEED, the
    // song, or a live input that is not frozen out. What FREEZE holds is kept for them, and dropped when FREEZE is let go.
    void silence();
    // Is there something that the song would bring back?
    bool hushed() const { return silenced() && (frozen_ || soundsAlone()); }
    // [main, while it stands still] The same for a recall that no block has taken in yet.
    bool recallsHushed() const { return standbyState_.load(std::memory_order_acquire) == kReady ? standby_.hushed : hushed(); }
    void seed(bool held);
    void learnGain() { gain_.learn(); }
    // [audio, or while it stands still] Before reset(): what kind of track this is.
    void route(Route r) { route_ = r; }

    void process(const float* inL, const float* inR, float* outL, float* outR, int frames);

    bool frozen() const { return frozen_; }
    bool resting() const; // nothing sounds and nothing will without new input, or the song if it is hushed()
    int untilBlock() const { return kBlock - at_; } // frames until the next block is made
    uint32_t tail() const; // frames until it rests

    // --- [main] recordings ---
    // Copies what is on the tape now. Safe while the audio thread runs.
    bool capture(Recording& to) const;
    // Puts a recording on the tape, frozen, at the start of the next block. Safe while the audio thread runs.
    bool recall(const Recording& from, bool hushed = false);
    void cancelRecall(); // when the audio thread has not come to it yet
    // [main] While this stays the same, so does what capture() gives. It moves with every block that is recorded.
    uint32_t recording() const { return written_.load(std::memory_order_acquire) + generation_.load(std::memory_order_acquire) + recalls_; }
    // [main] Is it still what the last recall() brought, when recording() gave `at`?
    bool recalled(uint32_t at) const;
    // [main] The mode it would be stored with; without `known`, a recall is still on its way.
    int recordedMode(bool& known) const;

    // --- [any] for the screen ---
    struct View
    {
        std::atomic<uint8_t> loudness[kOverview] = {};
        std::atomic<uint16_t> place[kPlaces] = {}; // 0 newest .. 65535 oldest
        std::atomic<uint8_t> level[kPlaces] = {};
        std::atomic<uint8_t> spectrum[kOverview] = {};
        std::atomic<uint16_t> head{0}, recorded{0}; // of the tape, 0 .. 65535
        std::atomic<uint32_t> starts{0};         // counts grains, echoes and loops
        std::atomic<uint8_t> flags{0};           // bit 0 frozen, 1 waves, 2 learning, 3 delay part of GRAIN, 4 notes held
        std::atomic<uint8_t> input{0}, output{0};   // peaks
        std::atomic<uint16_t> gain{100};           // of the input, in hundredths
        std::atomic<int16_t> modulator{0};       // -1000 .. 1000
    };
    const View& view() const { return view_; }
    // Whether somebody looks at it. While nobody does, only loudness, starts and the two peaks are kept up to date.
    bool watched = false;

private:
    struct Layout
    {
        int words = 0;
        bool stereo = true;
        int character = kClean, length = kAutoLength;
        bool operator==(const Layout& o) const { return words == o.words && stereo == o.stereo; }
    };
    struct Standby
    {
        uint32_t number = 0; // of the recall
        uint8_t loudness[kOverview] = {};
        int recorded = 0;
        Layout layout;
        bool textures = false, hushed = false;
        int mode = kGrain;
        uint8_t waves = 0;
    };

    void block();
    void smooth();
    void change();
    Layout wantedLayout() const;
    void freeze();
    void hush();
    void inputBlock(bool waves, float* l, float* r);
    void feedbackSoft(float* l, float* r, float amount);
    void feedbackLimit(float* l, float* r, float amount);
    void record(const float* l, const float* r);
    void afterFirst(int mode, float feedback);
    void show(int part, bool on);
    void clockSeeds(int from, int to);
    void stopPlayers();
    void forget();
    int notesNow(float* semitones, float* levels) const;

    // Sound
    float sampleRate_ = 44100.0f, blockSeconds_ = 0.0f;
    std::unique_ptr<char[]> memory_;
    int most_ = 0; // words in each tape
    Tape tape_, spare_; // the spare one is filled by the main thread and then takes the place of the other
    Random random_;
    TriggerGenerator generator_;
    GrainPool grains_;
    Delay delay_;
    Looper looper_;
    Stretcher stretcher_;
    Spectral spectral_;
    Diffuser diffuser_;
    PitchShifter shifter_;
    TapeMachine machine_;
    Ending ending_; // and the output, block after block
    Reverb reverb_;
    Limiter feedbackLimiter_, wetLimiter_;
    Svf dcBlock_[2], feedbackFilter_[2], lowPass_[2], highPass_[2];
    WaveVoice voice_;
    GainControl gain_;
    Modulator modulator_;
    RandomWalk pitchWalk_;

    // The block being filled, and the one being heard
    int at_ = 0;
    alignas(16) float in_[2][kBlock + kPad] = {}, back_[2][kBlock + kPad] = {};
    uint8_t hand_[kBlock] = {}, ticks_[kBlock] = {};
    Ramp dry_, wet_, mono_, inGain_;
    Ramp::Line dryLine_ = {1.0f, 0.0f}, monoLine_ = {0.0f, 0.0f};
    struct Levels
    {
        float send, time, tone; // of the reverb
        float direct;           // what the reverb leaves of the sound itself
        float heard, dry;       // the dry sound before and after that
    };
    Levels mixLevels(int mode, float mix, float reverb, float feedback, bool waves) const;
    bool playsWaves() const;
    bool wavesOnTape() const { return wavesOn_ && mode_ != kGrain; }
    int rootKey() const;
    int wavesKey() const;
    bool wavesNeedNotes() const;
    float darkL_ = 0.0f, darkR_ = 0.0f, darkening_[kCharacters] = {};

    // Smoothed controls
    struct Smooth
    {
        float time, size, pitch, density, shape, feedback, mix, reverb, spread, wave, timeRnd, sizeRnd, shapeRnd, pitchRnd;
    } now_ = {};
    bool first_ = true;
    float modValue_ = 0.0f;
    Spread sTime_, sSize_, sShape_, sPitch_;

    // What runs
    int mode_ = kGrain;
    Layout layout_;
    float duck_ = 0.0f;        // 0 .. 1, the wet sound's level around changes
    bool hushed_ = false;      // silenced, until something wakes it
    bool choked_ = false, woken_ = false; // since the last block
    float crossing_ = -1.5f;   // GRAIN: seconds into the delay part (above 0) or away from it
    bool wasDelay_ = false, wavesOn_ = false;
    bool frozen_ = false;
    float freezeLevel_ = 0.0f;
    static constexpr int kTailBlocks = 4;
    float tailKept_[2][kTailBlocks * kBlock] = {};
    int tailStored_ = 0, tailBlend_ = 0;

    // Notes and seeds
    struct Note
    {
        int16_t key;
        float velocity;
    };
    Note notes_[kNotes];
    int noteCount_ = 0;
    int lastKey_ = 60;
    int frozenKey_ = 48;     // of the waves on a frozen tape
    bool tapeNotes_ = false; // GRAIN, frozen waves: new grains come from the tape
    float lastVelocity_ = 1.0f, noteLevel_ = 1.0f;
    bool noteSeen_ = false;
    bool seedHeld_ = false, seedStart_ = false, glitchAsked_ = false;
    Route route_ = kRouteUnknown;
    int unheard_ = 1 << 24; // blocks since the input was last loud enough to count as one

    // Clock
    Song song_;
    double freeBeat_ = 0.0;
    int lastTick_ = -1;
    bool wasPlaying_ = false, wasMoving_ = false;
    bool moves() const { return song_.playing || song_.moves; }
    bool silenced() const { return ! woken_ && (choked_ ? ! moves() : hushed_); } // with what came since the last block
    bool soundsAlone() const { return controls.triggerOut || (playsWaves() && ! wavesNeedNotes()); }
    int pulse_ = 0, pulseGap_ = 0;

    // Rest
    int quietIn_ = 0, quietOut_ = 0;
    static constexpr int kShowParts = 16;
    int showPart_ = 0, partsSeen_ = 0; // the next one, and how many since the page was opened
    bool showed_ = false;               // the picture still has something on it
    int16_t bands_[kOverview + 1] = {}; // first partial of each band in the picture of the spectrum

    // Exchange with the main thread
    enum : uint32_t { kFreeBuffer, kReady, kBusy };
    std::atomic<uint32_t> standbyState_{kFreeBuffer};
    float* standbyTextures_[2] = {};
    uint16_t* standbyTurns_[2] = {};
    const int16_t* pendingData_ = nullptr; // [main] where the recording went that waits for the audio thread
    const float* pendingTextures_[2] = {};
    const uint16_t* pendingTurns_[2] = {};
    Standby standby_;
    int texturesFilled_ = 0;
    bool holdFreeze_ = false; // a recalled tape stays frozen until the control has said so once
    int holdBlocks_ = 0;
    std::atomic<uint32_t> generation_{0}; // odd while the layout is being changed
    std::atomic<const int16_t*> seenData_{nullptr};
    std::atomic<int> seenWords_{0}, seenHead_{0}, seenRecorded_{0}, seenMode_{0}, seenCharacter_{0}, seenLength_{0};
    std::atomic<bool> seenStereo_{true}, seenFrozen_{false};
    std::atomic<uint8_t> seenWaves_{0};
    std::atomic<uint32_t> written_{0};    // moves with every block that may change what is recorded
    uint32_t recalls_ = 0;                // [main]
    std::atomic<uint32_t> arrived_{0}, arrivedAt_{0}; // the recall that is on the tape, and written_ + generation_ then
    uint32_t published_ = 0;              // [audio] how the recording is described
    void publish(bool layoutToo);

    View view_;
    int column_ = -1;
    float columnPeak_ = 0.0f;
};

} // namespace cirrus
