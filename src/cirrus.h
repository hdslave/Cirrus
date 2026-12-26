// SPDX-License-Identifier: MIT
//
// The plug-in: hands the host's audio, notes, tempo and parameters to the engine, keeps the four memories, and saves
// what is frozen with the project.
#pragma once

#include "dsp/engine.h"
#include "packing.h"
#include "params.h"
#include "plugin_base.h"
#include "screen.h"

#include <sixteen/audio-input.h>

#include <atomic>

namespace cirrus
{

class Cirrus final : public PluginBase
{
public:
    static constexpr int kSlots = 4;
    explicit Cirrus(const clap_host_t* host);

    // --- [main] for the panel ---
    const Engine::View& view() const { return engine_.view(); }
    CirrusScreen& screen() { return screen_; }
    double sampleRate() const { return sampleRate_; }
    void seedDown();
    void seedUp();
    void learnGain();
    const Packed& slot(int i) const { return slots_[i]; }
    bool store(int i);
    bool recall(int i);
    void clearSlot(int i);
    void screenOpen(bool open);
    bool loadPreset(const char* key);

    static const clap_plugin_note_ports_t kNotePorts;
    static const clap_plugin_tail_t kTail;
    static const clap_plugin_preset_load_t kPresetLoad;
    static const sixteen_plugin_audio_input_t kAudioInput;

    // A bundled preset: what it changes from the defaults.
    struct Set
    {
        Param param;
        double value;
    };

protected:
    bool onActivate(double sampleRate) override;
    void onReset() override;
    clap_process_status onProcess(const clap_process_t* p) override;
    const void* onExtension(const char* id) override;
    void onParamChanged(uint32_t index, double value) override { apply(index, value); }
    bool writeMore(const clap_ostream_t* stream) override;
    bool readMore(const uint8_t* data, size_t size, const double* values) override;
    void applyMore() override;

private:
    void apply(uint32_t index, double value);
    void event(const clap_event_header_t* e, const clap_output_events_t* out);
    void stir();
    bool turnsKnob(const clap_event_header_t* e) const;
    bool play(Packed&& p, bool hushed = false);
    void noteOn(int port, int channel, int key, int id, double velocity);
    void noteOff(int port, int channel, int key, int id, bool choke, uint32_t time, const clap_output_events_t* out);
    const Packed& frozen();

    Engine engine_;
    bool ready_ = false;    // [main] the engine has its memory
    double readyRate_ = 0.0;
    Packed waiting_;           // [main] a frozen recording that has no engine yet
    Packed slots_[kSlots];     // [main]
    Packed read_[1 + kSlots];  // [main] between readMore and applyMore
    Packed frozen_;            // [main] what is frozen, as it was when the engine's recording() gave frozenAt_
    uint32_t frozenAt_ = 0;
    bool frozenRecalled_ = false; // it is what the engine's last recall() brought
    CirrusScreen screen_{*this};

    std::atomic<uint32_t> seeds_{0}, learns_{0};
    std::atomic<bool> seedHeld_{false}, screenOpen_{false};
    std::atomic<Route> route_{kRouteUnknown};

    // [audio]
    struct Held
    {
        int32_t id;
        int16_t port, channel, key;
    };
    static constexpr int kMostHeld = 32;
    Held held_[kMostHeld];
    int heldCount_ = 0;
    uint32_t seedsSeen_ = 0, learnsSeen_ = 0;
    bool seedSounding_ = false;
    bool standing_ = false; // the engine is at rest: it starts afresh at the first frame with a sound or an event
    bool unseen_ = false;   // it has worked since the page was last told so
    uint32_t quietBlocks_ = 0, sinceDrawn_ = 0, stillFor_ = 0;
};

} // namespace cirrus
