// SPDX-License-Identifier: MIT
//
// The whole plug-in under tools/cost.sh, which counts the instructions between bench_begin and bench_end: each preset for
// 64 frames, the first block after a rest, STOP pressed twice, a memory that is recalled while it plays, and the panel.
//   plugin-bench          names the scenes
//   plugin-bench SCENE    runs one
#include "canvas.h"
#include "cirrus.h"
#include "plugins.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" __attribute__((used, noinline)) void bench_begin() { __asm__ volatile("" : : : "memory"); }
extern "C" __attribute__((used, noinline)) void bench_end() { __asm__ volatile("" : : : "memory"); }

namespace
{
using namespace cirrus;

const char* const kPresetScenes[] = {
    "first-light", "slow-weather", "octave-dust", "backwards",  "clicks",      "eighth-notes", "sixteenth-rain", "hold-seed", "warm-cassette", "plain-echo",
    "dotted",      "rising-echo",  "many-taps",   "comb",       "beat-slicer", "swarm",        "thick-air",      "low-swarm", "stretch",       "fifth-above",
    "crawl",       "loop",         "dark-loop",   "glass",      "melted",      "robots",       "tremor",         "wave-cloud"};
const char* const kOther[] = {"wave-chord", "wave-plucks", "wave-notes-spectral", "wake", "stop", "silenced", "recall", "asleep", "asleep-turned", "storm-grain",
                              "storm-delay", "storm-swarm", "storm-stretch", "storm-loop", "storm-spectral", "grain-rate", "paint-full", "paint-moving", "paint-spectral", "paint-swarm",
                              "paint-stretch"};

const void* noExtension(const clap_host_t*, const char*) { return nullptr; }
void nothing(const clap_host_t*) {}
const clap_host_t kHost = {CLAP_VERSION_INIT, nullptr, "bench", "", "", "1", noExtension, nothing, nothing, nothing};

const clap_plugin_t* plugin = nullptr;
int64_t now = 0;
uint32_t noise = 1, hash = 2166136261u;
union Event
{
    clap_event_header_t header;
    clap_event_note_t note;
    clap_event_param_value_t value;
};
std::vector<Event> events; // for the next block
bool plays = true;

void set(Param p, double v)
{
    Event e{};
    e.value.header = {sizeof(clap_event_param_value_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    e.value.param_id = idOf(p);
    e.value.note_id = -1;
    e.value.port_index = e.value.channel = e.value.key = -1;
    e.value.value = v;
    events.push_back(e);
}

void block(bool measured, bool silent = false)
{
    alignas(16) float in[2][64], out[2][64];
    for (int i = 0; i < 64; ++i)
    {
        noise ^= noise << 13;
        noise ^= noise >> 17;
        noise ^= noise << 5;
        const double t = static_cast<double>(now + i) / 44100.0, beat = std::fmod(t, 0.5);
        const double x = 0.4 * std::exp(-beat * 9.0) * std::sin(2.0 * 3.14159265 * 90.0 * beat) + 0.1 * std::sin(2.0 * 3.14159265 * 330.0 * t) +
                         0.05 * static_cast<double>(static_cast<int32_t>(noise)) / 2147483648.0;
        in[0][i] = silent ? 0.0f : static_cast<float>(x);
        in[1][i] = silent ? 0.0f : static_cast<float>(x * 0.8);
    }
    float *ip[2] = {in[0], in[1]}, *op[2] = {out[0], out[1]};
    clap_audio_buffer_t ib{}, ob{};
    ib.data32 = ip;
    ob.data32 = op;
    ib.channel_count = ob.channel_count = 2;
    clap_event_transport_t t{};
    t.header = {sizeof t, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
    t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | (plays ? static_cast<uint32_t>(CLAP_TRANSPORT_IS_PLAYING) : 0u);
    t.tempo = 120.0;
    t.song_pos_beats = static_cast<clap_beattime>(static_cast<double>(now) / 22050.0 * CLAP_BEATTIME_FACTOR);
    const clap_input_events_t ie = {nullptr, [](const clap_input_events_t*) { return static_cast<uint32_t>(events.size()); },
                                    [](const clap_input_events_t*, uint32_t i) -> const clap_event_header_t* { return &events[i].header; }};
    const clap_output_events_t oe = {nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
    clap_process_t p{};
    p.steady_time = now;
    p.frames_count = 64;
    p.transport = &t;
    p.audio_inputs = &ib;
    p.audio_outputs = &ob;
    p.audio_inputs_count = p.audio_outputs_count = 1;
    p.in_events = &ie;
    p.out_events = &oe;
    if (measured)
        bench_begin();
    plugin->process(plugin, &p);
    if (measured)
        bench_end();
    now += 64;
    events.clear();
    for (const auto& channel : out)
        for (float v : channel)
        {
            uint32_t w;
            std::memcpy(&w, &v, sizeof w);
            hash = (hash ^ w) * 16777619u;
        }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        for (const char* s : kPresetScenes)
            std::puts(s);
        for (const char* s : kOther)
            std::puts(s);
        return 0;
    }
#if defined(__arm__)
    uint32_t mode;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(mode | (1u << 24)));
#endif
    const std::string scene = argv[1];
    plugin = createPlugin(&kHost);
    plugin->init(plugin);
    Cirrus& m = *static_cast<Cirrus*>(PluginBase::from(plugin));
    const bool preset = m.loadPreset(scene.c_str());
    if (scene == "paint-spectral")
        m.loadPreset("glass");
    const bool chord = scene == "wave-chord" || scene == "wave-plucks" || scene == "wave-notes-spectral";
    if (chord)
        m.loadPreset(scene == "wave-chord" ? "wave-cloud" : scene == "wave-plucks" ? "wave-plucks" : "glass");
    if (scene == "paint-swarm")
        m.loadPreset("thick-air");
    if (scene == "paint-stretch")
        m.loadPreset("stretch");
    // As the host does: an effect on a track, or an instrument.
    static_cast<const sixteen_plugin_audio_input_t*>(plugin->get_extension(plugin, SIXTEEN_EXT_AUDIO_INPUT))
        ->set_source(plugin, chord ? SIXTEEN_INPUT_EXTERNAL : SIXTEEN_INPUT_TRACK);
    plugin->activate(plugin, 44100.0, 1, 64);
    plugin->start_processing(plugin);
    if (scene == "hold-seed")
        m.seedDown();
    if (preset)
    {
        for (int i = 0; i < 2100; ++i)
            block(i >= 1100);
    }
    else if (chord)
    {
        // Eight keys, all struck again every half second
        for (int i = 0; i < 2100; ++i)
        {
            if (i % 344 == 0)
                for (const int16_t key : {36, 43, 48, 52, 55, 60, 64, 67})
                {
                    Event e{};
                    e.note = {{sizeof(clap_event_note_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0}, -1, 0, 0, key, 0.8};
                    events.push_back(e);
                }
            block(i >= 1000, true);
        }
    }
    else if (scene == "wake")
    {
        for (int n = 0; n < 12; ++n)
        {
            for (int i = 0; i < 100; ++i)
                block(i == 0);
            for (int i = 0; i < 6200; ++i)
                block(false, true);
        }
    }
    else if (scene == "stop")
    {
        // The block in which everything is silenced, the two after it, and the first of the next note, in every mode
        const auto key = [](uint16_t type) {
            Event e{};
            e.note = {{sizeof(clap_event_note_t), 0, CLAP_CORE_EVENT_SPACE_ID, type, 0}, -1, 0, 0, 60, 0.8};
            events.push_back(e);
        };
        set(pMix, 1.0);
        set(pReverb, 0.8);
        set(pFeedback, 0.8);
        set(pPitch, 7.0);
        set(pDensity, 0.9);
        set(pCharacter, kWornTape);
        for (int n = 0; n < 12; ++n)
        {
            set(pMode, n % 6);
            set(pFreeze, 0);
            for (int i = 0; i < 300; ++i)
            {
                if (i == 0)
                    key(CLAP_EVENT_NOTE_ON);
                if (i == 250 && n >= 6)
                    set(pFreeze, 1);
                block(i == 0);
            }
            key(CLAP_EVENT_NOTE_CHOKE);
            for (int i = 0; i < 40; ++i)
                block(i < 3);
        }
    }
    else if (scene == "silenced")
    {
        // STOP pressed twice while FREEZE holds a heavy sound
        m.loadPreset("thick-air");
        for (int i = 0; i < 1200; ++i)
            block(false);
        set(pFreeze, 1);
        for (int i = 0; i < 200; ++i)
            block(false, true);
        plays = false;
        Event e{};
        e.note = {{sizeof(clap_event_note_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_CHOKE, 0}, -1, -1, -1, -1, 0.0};
        events.push_back(e);
        for (int i = 0; i < 1000; ++i)
            block(i >= 100, true);
    }
    else if (scene == "asleep" || scene == "asleep-turned")
    {
        // A silent track, and the same while the song turns eight of its knobs
        for (int i = 0; i < 2200; ++i)
        {
            if (scene == "asleep-turned" && i >= 1000)
                for (const Param p : {pTime, pSize, pDensity, pShape, pFeedback, pMix, pReverb, pToDensity})
                    set(p, 0.2 + 0.0005 * (i - 1000));
            block(i >= 1200, true);
        }
    }
    else if (scene.rfind("storm-", 0) == 0)
    {
        // Every depth all the way up and a square to move them: the most the knobs can ask for
        const char* const names[] = {"grain", "delay", "swarm", "stretch", "loop", "spectral"};
        for (int k = 0; k < 6; ++k)
            if (scene.substr(6) == names[k])
                set(pMode, k);
        for (const Param p : {pToTime, pToSize, pToPitch, pToShape, pToDensity, pToFeedback, pToReverb, pSpread, pTimeRnd, pSizeRnd, pShapeRnd, pPitchRnd, pMix})
            set(p, 1.0);
        set(pModShape, kModSquare);
        set(pModRate, 0.8);
        set(pDensity, 0.0);
        set(pPitch, 7.0);
        set(pReverb, 0.5);
        for (int i = 0; i < 2100; ++i)
            block(i >= 1100);
    }
    else if (scene == "grain-rate")
    {
        // Grains from a square wave far up in DENSITY: the most of them that start at once
        set(pDensity, 0.0);
        set(pToDensity, 1.0);
        set(pModShape, kModSquare);
        set(pModRate, 0.7);
        for (int i = 0; i < 2100; ++i)
            block(i >= 1100);
    }
    else if (scene == "recall")
    {
        for (int i = 0; i < 1000; ++i)
            block(false);
        m.store(0);
        for (int n = 0; n < 6; ++n)
        {
            m.recall(0);
            for (int i = 0; i < 60; ++i)
                block(true);
        }
    }
    else
    {
        std::vector<uint32_t> pixels(780 * 285);
        Canvas c(pixels.data(), 780, 285, 780);
        m.screen().open(780, 285);
        m.screenOpen(true); // the engine keeps the picture up to date only while somebody looks
        sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
        m.screen().paint(c, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
        for (int i = 0; i < 1500; ++i)
            block(false);
        for (int n = 0; n < 40; ++n)
        {
            for (int i = 0; i < 23; ++i)
                block(false);
            bench_begin();
            m.screen().paint(c, scene == "paint-full", dirty, SIXTEEN_SCREEN_MAX_DIRTY, 1000 + static_cast<uint32_t>(n) * 33); // with the host's clock, so that the sky moves
            bench_end();
        }
        for (uint32_t p : pixels)
            hash = (hash ^ p) * 16777619u;
    }
    std::printf("%s %08x\n", scene.c_str(), hash);
    plugin->stop_processing(plugin);
    plugin->deactivate(plugin);
    plugin->destroy(plugin);
    return 0;
}
