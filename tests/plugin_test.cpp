// SPDX-License-Identifier: MIT
//
// The plug-in as a host sees it.
//   cirrus-plugin-test Cirrus.clap                  the test
//   cirrus-plugin-test Cirrus.clap --shots FOLDER   pictures of the panel as PNG files
//   cirrus-plugin-test Cirrus.clap --render FOLDER  the presets on a drum pattern and chords, as WAV files
#include <clap/clap.h>
#include <sixteen/audio-input.h>
#include <sixteen/screen-v1.h>
#include <sixteen/screen.h>

#include "measure.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{
std::atomic<int> gChecks{0}, gFailed{0};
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

void check(bool ok, const std::string& what)
{
    ++gChecks;
    if (! ok)
    {
        ++gFailed;
        std::printf("FAILED: %s\n", what.c_str());
    }
}

constexpr int kW = SIXTEEN_SCREEN_DEFAULT_WIDTH, kH = SIXTEEN_SCREEN_DEFAULT_HEIGHT;
constexpr double kPi = 3.14159265358979323846;

struct Rng
{
    uint32_t s = 1;
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<uint32_t>(n)); }
    float bipolar() { return static_cast<float>(static_cast<int32_t>(next())) / 2147483648.0f; }
};

const clap_plugin_factory_t* gFactory = nullptr;
const clap_preset_discovery_factory_t* gPresets = nullptr;
const char* gId = nullptr;

// ---- The host -----------------------------------------------------------------------------------------------------

struct Host
{
    clap_host_t host;
    std::atomic<int> redraws{0}, dirty{0}, processRequests{0}, wakes{0}, callbacks{0}, flushes{0}, rescans{0}, loaded{0}, loadErrors{0};
    // Everything that makes a host do work of its own.
    int calls() const { return redraws + dirty + wakes + callbacks + flushes + rescans; }
    void forget() { redraws = dirty = wakes = callbacks = flushes = rescans = 0; }
    std::atomic<int> suggested{-1};

    Host()
    {
        host = {CLAP_VERSION_INIT, this, "cirrus-test", "hdslave", "", "1", extension,
                [](const clap_host_t*) {}, [](const clap_host_t* h) { ++of(h).processRequests; ++of(h).wakes; }, [](const clap_host_t* h) { ++of(h).callbacks; }};
    }
    static Host& of(const clap_host_t* h) { return *static_cast<Host*>(h->host_data); }
    static const void* extension(const clap_host_t*, const char* id)
    {
        static const sixteen_host_screen_t screen = {
            sizeof(sixteen_host_screen_t), SIXTEEN_SCREEN_VERSION,
            [](const void* h) { ++of(static_cast<const clap_host_t*>(h)).redraws; }};
        static const clap_host_state_t state = {[](const clap_host_t* h) { ++of(h).dirty; }};
        static const clap_host_params_t params = {[](const clap_host_t* h, clap_param_rescan_flags) { ++of(h).rescans; },
                                                  [](const clap_host_t*, clap_id, clap_param_clear_flags) {}, [](const clap_host_t* h) { ++of(h).flushes; }};
        static const clap_host_remote_controls_t pages = {[](const clap_host_t*) {},
                                                          [](const clap_host_t* h, clap_id page) { of(h).suggested = static_cast<int>(page); }};
        static const clap_host_preset_load_t presets = {
            [](const clap_host_t* h, uint32_t, const char*, const char*, int32_t, const char*) { ++of(h).loadErrors; },
            [](const clap_host_t* h, uint32_t, const char*, const char*) { ++of(h).loaded; }};
        if (! std::strcmp(id, SIXTEEN_EXT_SCREEN_HOST))
            return &screen;
        if (! std::strcmp(id, CLAP_EXT_STATE))
            return &state;
        if (! std::strcmp(id, CLAP_EXT_PARAMS))
            return &params;
        if (! std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS))
            return &pages;
        if (! std::strcmp(id, CLAP_EXT_PRESET_LOAD))
            return &presets;
        return nullptr;
    }
};

union Event
{
    clap_event_header_t header;
    clap_event_param_value_t param;
    clap_event_note_t note;
    clap_event_midi_t midi;
};
struct Timed
{
    int64_t at;
    Event e;
};

Timed setParam(int64_t at, clap_id id, double v)
{
    Timed t{at, {}};
    t.e.param = {};
    t.e.param.header = {sizeof t.e.param, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    t.e.param.param_id = id;
    t.e.param.note_id = t.e.param.port_index = t.e.param.channel = t.e.param.key = -1;
    t.e.param.value = v;
    return t;
}
Timed note(int64_t at, uint16_t type, int key, int id = -1, double velocity = 0.8, int channel = 0)
{
    Timed t{at, {}};
    t.e.note = {};
    t.e.note.header = {sizeof t.e.note, 0, CLAP_CORE_EVENT_SPACE_ID, type, 0};
    t.e.note.note_id = id;
    t.e.note.port_index = static_cast<int16_t>(key < 0 ? -1 : 0);
    t.e.note.channel = static_cast<int16_t>(channel);
    t.e.note.key = static_cast<int16_t>(key);
    t.e.note.velocity = velocity;
    return t;
}

struct Audio
{
    std::vector<float> l, r;
    int sleeps = 0;
    int64_t firstSleep = -1;
    bool asleep = false; // at the end
    double peak(size_t from = 0, size_t to = SIZE_MAX) const
    {
        double p = 0.0;
        const size_t end = std::min({to, l.size(), r.size()});
        for (size_t i = from; i < end; ++i)
            p = std::max({p, std::fabs(static_cast<double>(l[i])), std::fabs(static_cast<double>(r[i]))});
        return p;
    }
    bool finite() const
    {
        for (size_t i = 0; i < l.size(); ++i)
            if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                return false;
        return true;
    }
};
double difference(const Audio& a, const Audio& b)
{
    double d = 0.0;
    for (size_t i = 0; i < std::min(a.l.size(), b.l.size()); ++i)
        d = std::max({d, std::fabs(static_cast<double>(a.l[i]) - b.l[i]), std::fabs(static_cast<double>(a.r[i]) - b.r[i])});
    return d;
}

using Source = std::function<void(int64_t frame, float& l, float& r)>;

struct Plugin
{
    Host host;
    const clap_plugin_t* p = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
    const clap_plugin_preset_load_t* presets = nullptr;
    const clap_plugin_remote_controls_t* pages = nullptr;
    const sixteen_plugin_screen_t* screen = nullptr;
    const sixteen_plugin_audio_input_t* input = nullptr;
    bool active = false, processing = false;
    int64_t now = 0; // frames
    double tempo = 120.0;
    bool playing = true, inPlace = false, obeySleep = true, tellsBeats = true;
    std::vector<Event> out;
    std::map<clap_id, int> open; // gestures
    bool gestureFault = false;

    // The host says whether this is an effect or an instrument. DriftOS always does, others may not.
    explicit Plugin(int route = SIXTEEN_INPUT_TRACK)
    {
        p = gFactory->create_plugin(gFactory, &host.host, gId);
        if (! p || ! p->init(p))
        {
            std::printf("FAILED: the plug-in does not start\n");
            std::exit(1);
        }
        params = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
        state = static_cast<const clap_plugin_state_t*>(p->get_extension(p, CLAP_EXT_STATE));
        presets = static_cast<const clap_plugin_preset_load_t*>(p->get_extension(p, CLAP_EXT_PRESET_LOAD));
        pages = static_cast<const clap_plugin_remote_controls_t*>(p->get_extension(p, CLAP_EXT_REMOTE_CONTROLS));
        screen = static_cast<const sixteen_plugin_screen_t*>(p->get_extension(p, SIXTEEN_EXT_SCREEN));
        input = static_cast<const sixteen_plugin_audio_input_t*>(p->get_extension(p, SIXTEEN_EXT_AUDIO_INPUT));
        if (! params || ! state || ! presets || ! pages || ! screen || ! input)
        {
            std::printf("FAILED: an extension is missing\n");
            std::exit(1);
        }
        if (route >= 0)
            input->set_source(p, static_cast<uint32_t>(route));
    }
    Plugin(const Plugin&) = delete;
    ~Plugin()
    {
        deactivate();
        p->destroy(p);
    }
    void activate(double rate = 44100.0)
    {
        active = p->activate(p, rate, 1, 64);
        check(active, "activate");
    }
    void deactivate()
    {
        if (processing)
            p->stop_processing(p);
        processing = false;
        if (active)
            p->deactivate(p);
        active = false;
    }
    clap_id id(const char* name) const
    {
        for (uint32_t i = 0; i < params->count(p); ++i)
        {
            clap_param_info_t info{};
            params->get_info(p, i, &info);
            if (! std::strcmp(info.name, name))
                return info.id;
        }
        std::printf("FAILED: no parameter %s\n", name);
        std::exit(1);
    }
    double value(const char* name) const
    {
        double v = 0.0;
        params->get_value(p, id(name), &v);
        return v;
    }
    static bool push(const clap_output_events_t* l, const clap_event_header_t* e)
    {
        auto& self = *static_cast<Plugin*>(l->ctx);
        Event copy{};
        std::memcpy(&copy, e, std::min<size_t>(e->size, sizeof copy));
        self.out.push_back(copy);
        if (e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || e->type == CLAP_EVENT_PARAM_GESTURE_END)
        {
            const clap_id which = reinterpret_cast<const clap_event_param_gesture_t*>(e)->param_id;
            int& n = self.open[which];
            n += e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? 1 : -1;
            self.gestureFault = self.gestureFault || n < 0 || n > 1;
        }
        return true;
    }
    void set(const char* name, double v)
    {
        const Timed t = setParam(0, id(name), v);
        const clap_input_events_t in = {const_cast<Event*>(&t.e), [](const clap_input_events_t*) -> uint32_t { return 1; },
                                        [](const clap_input_events_t* l, uint32_t) { return &static_cast<const Event*>(l->ctx)->header; }};
        const clap_output_events_t o = {this, push};
        params->flush(p, &in, &o);
    }
    bool preset(const char* key) { return presets->from_location(p, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key); }

    // Runs for n frames. Event times count from the start of this run.
    Audio run(int64_t n, const Source& source, std::vector<Timed> events = {}, std::vector<int> blocks = {64})
    {
        std::stable_sort(events.begin(), events.end(), [](const Timed& a, const Timed& b) { return a.at < b.at; });
        Audio a;
        a.l.reserve(static_cast<size_t>(n));
        a.r.reserve(static_cast<size_t>(n));
        size_t next = 0, turn = 0;
        bool asleep = false;
        for (int64_t at = 0; at < n;)
        {
            const auto frames = static_cast<uint32_t>(std::min<int64_t>(blocks[turn++ % blocks.size()], n - at));
            alignas(16) float in[2][1024], outs[2][1024];
            bool silent = true;
            for (uint32_t i = 0; i < frames; ++i)
            {
                in[0][i] = in[1][i] = 0.0f;
                if (source)
                    source(now + i, in[0][i], in[1][i]);
                silent = silent && in[0][i] == 0.0f && in[1][i] == 0.0f;
                outs[0][i] = outs[1][i] = 7.0f; // must be written
            }
            std::vector<Event> list;
            while (next < events.size() && events[next].at < at + frames)
            {
                list.push_back(events[next].e);
                list.back().header.time = static_cast<uint32_t>(events[next].at - at);
                ++next;
            }
            if (asleep && obeySleep && silent && list.empty() && host.processRequests == 0)
            {
                a.l.insert(a.l.end(), frames, 0.0f);
                a.r.insert(a.r.end(), frames, 0.0f);
                at += frames;
                now += frames;
                continue;
            }
            host.processRequests = 0;
            if (! processing)
                processing = p->start_processing(p);
            float* inP[2] = {in[0], in[1]};
            float* outP[2] = {outs[0], outs[1]};
            clap_audio_buffer_t ib{}, ob{};
            ib.data32 = inP;
            ob.data32 = inPlace ? inP : outP;
            ib.channel_count = ob.channel_count = 2;
            const clap_input_events_t ie = {&list, [](const clap_input_events_t* l) { return static_cast<uint32_t>(static_cast<std::vector<Event>*>(l->ctx)->size()); },
                                            [](const clap_input_events_t* l, uint32_t i) -> const clap_event_header_t* { return &(*static_cast<std::vector<Event>*>(l->ctx))[i].header; }};
            const clap_output_events_t oe = {this, push};
            clap_event_transport_t t{};
            t.header = {sizeof t, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
            t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_TIME_SIGNATURE | (tellsBeats ? static_cast<uint32_t>(CLAP_TRANSPORT_HAS_BEATS_TIMELINE) : 0u) |
                      (playing ? static_cast<uint32_t>(CLAP_TRANSPORT_IS_PLAYING) : 0u);
            t.tempo = tempo;
            t.tsig_num = t.tsig_denom = 4;
            t.song_pos_beats = playing ? static_cast<clap_beattime>(static_cast<double>(now) / 44100.0 * tempo / 60.0 * CLAP_BEATTIME_FACTOR) : 0;
            clap_process_t pr{};
            pr.steady_time = now;
            pr.frames_count = frames;
            pr.transport = &t;
            pr.audio_inputs = &ib;
            pr.audio_outputs = &ob;
            pr.audio_inputs_count = pr.audio_outputs_count = 1;
            pr.in_events = &ie;
            pr.out_events = &oe;
            const clap_process_status s = p->process(p, &pr);
            check(s != CLAP_PROCESS_ERROR, "process");
            asleep = s == CLAP_PROCESS_SLEEP;
            if (asleep)
            {
                ++a.sleeps;
                if (a.firstSleep < 0)
                    a.firstSleep = at;
            }
            a.l.insert(a.l.end(), ob.data32[0], ob.data32[0] + frames);
            a.r.insert(a.r.end(), ob.data32[1], ob.data32[1] + frames);
            at += frames;
            now += frames;
        }
        a.asleep = asleep;
        return a;
    }

    std::vector<uint8_t> save() const
    {
        std::vector<uint8_t> bytes;
        const clap_ostream_t s = {&bytes, [](const clap_ostream_t* st, const void* data, uint64_t n) -> int64_t {
                                      // As a host may: only part of a large write at a time.
                                      n = std::min<uint64_t>(n, 100000);
                                      auto& v = *static_cast<std::vector<uint8_t>*>(st->ctx);
                                      v.insert(v.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n);
                                      return static_cast<int64_t>(n);
                                  }};
        check(state->save(p, &s), "save the state");
        return bytes;
    }
    bool load(const std::vector<uint8_t>& bytes)
    {
        std::pair<const std::vector<uint8_t>*, size_t> at{&bytes, 0};
        const clap_istream_t s = {&at, [](const clap_istream_t* st, void* data, uint64_t n) -> int64_t {
                                      auto& a = *static_cast<std::pair<const std::vector<uint8_t>*, size_t>*>(st->ctx);
                                      n = std::min<uint64_t>({n, a.first->size() - a.second, 70001});
                                      if (n > 0)
                                          std::memcpy(data, a.first->data() + a.second, n);
                                      a.second += n;
                                      return static_cast<int64_t>(n);
                                  }};
        return state->load(p, &s);
    }
};

// ---- Sounds to feed it --------------------------------------------------------------------------------------------

// A drum pattern in 120 bpm with a chord under it.
void music(int64_t f, float& l, float& r)
{
    const double t = static_cast<double>(f) / 44100.0;
    const double inBeat = std::fmod(t, 0.5), inHat = std::fmod(t + 0.125, 0.25);
    const auto beat = static_cast<int64_t>(t * 2.0) % 4;
    double x = 0.55 * std::exp(-inBeat * 14.0) * std::sin(2.0 * kPi * (50.0 * inBeat + 3.0 * (1.0 - std::exp(-inBeat * 40.0))));
    const uint32_t n = static_cast<uint32_t>(f) * 2654435761u;
    const double noise = static_cast<double>(static_cast<int32_t>(n ^ (n >> 13) ^ (n << 7))) / 2147483648.0;
    if (beat & 1)
        x += 0.3 * std::exp(-inBeat * 25.0) * noise;
    x += 0.08 * std::exp(-inHat * 90.0) * noise;
    const double bar = std::fmod(t, 2.0);
    const double root = static_cast<int64_t>(t / 2.0) % 2 ? 174.61 : 220.0;
    double chord = 0.0;
    for (double ratio : {1.0, 1.189207, 1.498307, 2.0})
        chord += std::sin(2.0 * kPi * root * ratio * t) + 0.3 * std::sin(4.0 * kPi * root * ratio * t);
    chord *= 0.05 * std::exp(-bar * 1.2);
    l = static_cast<float>(x + chord);
    r = static_cast<float>(x + chord * 0.8 + 0.02 * std::sin(2.0 * kPi * root * 3.0 * t) * std::exp(-bar));
}

struct PresetName
{
    std::string name, key;
};
std::vector<PresetName> presetList()
{
    static std::vector<PresetName> list;
    list.clear();
    const auto* d = gPresets->get_descriptor(gPresets, 0);
    clap_preset_discovery_indexer_t indexer{};
    indexer.clap_version = CLAP_VERSION_INIT;
    indexer.name = "test";
    indexer.declare_filetype = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_filetype_t*) { return true; };
    indexer.declare_location = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_location_t* l) {
        return l->kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && ! l->location;
    };
    indexer.declare_soundpack = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_soundpack_t*) { return true; };
    indexer.get_extension = [](const clap_preset_discovery_indexer_t*, const char*) -> const void* { return nullptr; };
    const auto* provider = gPresets->create(gPresets, &indexer, d->id);
    check(provider && provider->init(provider), "the preset provider starts");
    clap_preset_discovery_metadata_receiver_t get{};
    get.on_error = [](const clap_preset_discovery_metadata_receiver_t*, int32_t, const char*) {};
    get.begin_preset = [](const clap_preset_discovery_metadata_receiver_t*, const char* name, const char* key) {
        list.push_back({name, key});
        return true;
    };
    get.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t*, const clap_universal_plugin_id_t* i) {
        check(! std::strcmp(i->abi, "clap") && ! std::strcmp(i->id, gId), "a preset names the plug-in");
    };
    get.set_soundpack_id = [](const clap_preset_discovery_metadata_receiver_t*, const char*) {};
    get.set_flags = [](const clap_preset_discovery_metadata_receiver_t*, uint32_t) {};
    check(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &get), "the presets are listed");
    provider->destroy(provider);
    return list;
}

// ---- Pictures -----------------------------------------------------------------------------------------------------

struct Picture
{
    static constexpr int kStride = kW + 12, kGuard = 4;
    std::vector<uint32_t> px = std::vector<uint32_t>(static_cast<size_t>(kStride) * (kH + 2 * kGuard), 0x12345678u);
    uint32_t* at(int x, int y) { return &px[static_cast<size_t>((y + kGuard) * kStride + x)]; }
    sixteen_screen_surface_t surface()
    {
        sixteen_screen_surface_t s{};
        s.pixels = at(0, 0);
        s.width = kW;
        s.height = kH;
        s.stride = kStride;
        return s;
    }
    bool guardsIntact()
    {
        for (int y = -kGuard; y < kH + kGuard; ++y)
            for (int x = 0; x < kStride; ++x)
                if ((y < 0 || y >= kH || x >= kW) && *at(x, y) != 0x12345678u)
                    return false;
        return true;
    }
    bool same(Picture& b, int* wx = nullptr, int* wy = nullptr, int fromRow = 0)
    {
        for (int y = fromRow; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                if (*at(x, y) != *b.at(x, y))
                {
                    if (wx)
                        *wx = x, *wy = y;
                    return false;
                }
        return true;
    }
};

uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0)
{
    c = ~c;
    for (size_t i = 0; i < n; ++i)
    {
        c ^= p[i];
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}
void writePng(const std::string& path, Picture& pic)
{
    auto big = [](std::vector<uint8_t>& v, uint32_t x) {
        for (int s = 24; s >= 0; s -= 8)
            v.push_back(static_cast<uint8_t>(x >> s));
    };
    std::vector<uint8_t> raw;
    for (int y = 0; y < kH; ++y)
    {
        raw.push_back(0);
        for (int x = 0; x < kW; ++x)
            for (int s : {16, 8, 0})
                raw.push_back(static_cast<uint8_t>(*pic.at(x, y) >> s));
    }
    std::vector<uint8_t> z = {0x78, 0x01}; // stored, not compressed
    for (size_t i = 0; i < raw.size(); i += 65535)
    {
        const size_t n = std::min<size_t>(65535, raw.size() - i);
        z.push_back(i + n == raw.size());
        for (size_t v : {n & 255, n >> 8, ~n & 255, (~n >> 8) & 255})
            z.push_back(static_cast<uint8_t>(v));
        z.insert(z.end(), raw.begin() + static_cast<long>(i), raw.begin() + static_cast<long>(i + n));
    }
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw)
    {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    big(z, b << 16 | a);
    std::vector<uint8_t> file = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        big(file, static_cast<uint32_t>(data.size()));
        std::vector<uint8_t> body(type, type + 4);
        body.insert(body.end(), data.begin(), data.end());
        file.insert(file.end(), body.begin(), body.end());
        big(file, crc32(body.data(), body.size()));
    };
    std::vector<uint8_t> head;
    big(head, kW);
    big(head, kH);
    for (uint8_t v : {8, 2, 0, 0, 0})
        head.push_back(v);
    chunk("IHDR", head);
    chunk("IDAT", z);
    chunk("IEND", {});
    if (FILE* f = std::fopen(path.c_str(), "wb"))
    {
        std::fwrite(file.data(), 1, file.size(), f);
        std::fclose(f);
    }
}
void writeWav(const std::string& path, const Audio& a)
{
    std::vector<uint8_t> f;
    auto put = [&](uint32_t v, int n) {
        for (int i = 0; i < n; ++i)
            f.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    auto tag = [&](const char* s) { f.insert(f.end(), s, s + 4); };
    const auto bytes = static_cast<uint32_t>(a.l.size() * 4);
    tag("RIFF"), put(36 + bytes, 4), tag("WAVE"), tag("fmt "), put(16, 4), put(1, 2), put(2, 2), put(44100, 4), put(176400, 4), put(4, 2), put(16, 2);
    tag("data"), put(bytes, 4);
    for (size_t i = 0; i < a.l.size(); ++i)
        for (float x : {a.l[i], a.r[i]})
            put(static_cast<uint32_t>(std::lrint(std::min(std::max(x, -1.0f), 1.0f) * 32767.0f)) & 0xffff, 2);
    if (FILE* o = std::fopen(path.c_str(), "wb"))
    {
        std::fwrite(f.data(), 1, f.size(), o);
        std::fclose(o);
    }
}

void tap(Plugin& p, int x, int y)
{
    p.screen->touch(p.p, SIXTEEN_TOUCH_DOWN, x, y);
    p.screen->touch(p.p, SIXTEEN_TOUCH_UP, x, y);
}
// The middle of a page's tab.
void openPage(Plugin& p, int page) { tap(p, 682 * (2 * page + 1) / 14, 268); }

// ---- The tests ----------------------------------------------------------------------------------------------------

void testDescription()
{
    Plugin p;
    const uint32_t n = p.params->count(p.p);
    std::set<clap_id> ids;
    for (uint32_t i = 0; i < n; ++i)
    {
        clap_param_info_t info{};
        check(p.params->get_info(p.p, i, &info), "parameter info");
        ids.insert(info.id);
        const std::string name = info.name;
        check(info.min_value < info.max_value && info.default_value >= info.min_value && info.default_value <= info.max_value, name + ": range");
        for (double at : {info.min_value, info.default_value, info.max_value})
        {
            char text[64] = "";
            check(p.params->value_to_text(p.p, info.id, at, text, sizeof text) && text[0], name + ": text");
            double back = -999.0;
            const double range = info.max_value - info.min_value;
            check(p.params->text_to_value(p.p, info.id, text, &back) && std::fabs(back - at) < range * 0.02, name + ": \"" + text + "\" reads back");
        }
    }
    check(ids.size() == n, "every parameter has its own id");
    std::set<clap_id> onPages;
    for (uint32_t i = 0; i < p.pages->count(p.p); ++i)
    {
        clap_remote_controls_page_t page{};
        check(p.pages->get(p.p, i, &page), "page");
        for (int k = 0; k < 8; ++k)
            if (page.param_ids[k] != CLAP_INVALID_ID)
            {
                check(ids.count(page.param_ids[k]) == 1 && k < 6, std::string(page.page_name) + ": encoders");
                onPages.insert(page.param_ids[k]);
            }
    }
    check(onPages == ids, "every parameter is on a page");
    const auto* notes = static_cast<const clap_plugin_note_ports_t*>(p.p->get_extension(p.p, CLAP_EXT_NOTE_PORTS));
    check(notes && notes->count(p.p, true) == 1 && notes->count(p.p, false) == 0, "one note input");
}

std::vector<Timed> busy(Plugin& p, int64_t frames, uint32_t seed)
{
    // Notes and knob movements at any frame.
    Rng rng{seed};
    std::vector<Timed> e;
    const char* const knobs[] = {"Time", "Size", "Density", "Shape", "Feedback", "Reverb", "Mix", "Spread"};
    for (int i = 0; i < 24; ++i)
        e.push_back(setParam(rng.below(static_cast<int>(frames)), p.id(knobs[rng.below(8)]), rng.below(1000) / 1000.0));
    for (int i = 0; i < 8; ++i)
    {
        const int at = rng.below(static_cast<int>(frames) - 9000), key = 48 + rng.below(24);
        e.push_back(note(at, CLAP_EVENT_NOTE_ON, key, i));
        e.push_back(note(at + 200 + rng.below(8000), CLAP_EVENT_NOTE_OFF, key, i));
    }
    return e;
}

void testPresetsAndSplits(const std::vector<PresetName>& list)
{
    check(list.size() >= 24, "enough presets");
    std::set<std::string> keys;
    for (const PresetName& preset : list)
    {
        check(keys.insert(preset.key).second, preset.key + ": its own key");
        if (! mine())
            continue;
        const int64_t frames = 44100 * 3;
        auto play = [&](std::vector<int> blocks, bool inPlace) {
            Plugin p;
            p.inPlace = inPlace;
            check(p.preset(preset.key.c_str()) && p.host.loaded == 1 && p.host.rescans > 0, preset.key + ": loads");
            p.activate();
            return p.run(frames, music, busy(p, frames, 77), std::move(blocks));
        };
        const Audio whole = play({64}, false);
        check(whole.finite(), preset.key + ": finite");
        const double peak = whole.peak(22050);
        check(peak > 0.03 && peak < 1.6, preset.key + ": peak " + std::to_string(peak));
        const double d = difference(whole, play({1, 7, 64, 33, 2, 64, 15, 48}, true));
        check(d < 2e-4, preset.key + ": other blocks and one shared buffer differ by " + std::to_string(d));
    }
    Plugin p;
    check(! p.preset("nothing") && p.host.loadErrors == 1, "an unknown preset is refused");
}

void testState()
{
    // A frozen tape and memories in every mode come back as they were.
    for (int mode = 0; mode < 6; ++mode)
    {
        if (! mine())
            continue;
        const std::string name = "state of mode " + std::to_string(mode);
        Plugin a;
        a.activate();
        a.set("Mode", mode);
        a.set("Buffer", 3); // 4 s
        a.set("Mix", 1.0);
        a.set("Size", 0.7);
        a.run(44100 * 3, music);
        std::vector<uint8_t> plain = a.save();
        check(plain.size() < 2000, name + ": small while nothing is frozen (" + std::to_string(plain.size()) + ")");
        a.set("Freeze", 1.0);
        a.run(44100 / 2, music);
        const int dirty = a.host.dirty;
        a.screen->on_open(a.p, kW, kH);
        tap(a, 600, 180); // memory 1
        check(a.host.dirty > dirty, name + ": a memory marks the project as changed");
        const Audio before = a.run(44100, {});
        const std::vector<uint8_t> saved = a.save();
        check(saved.size() > 20000, name + ": holds the recording (" + std::to_string(saved.size()) + ")");
        std::printf("    %s takes %zu bytes\n", name.c_str(), saved.size());

        Plugin b; // loaded before it is active, as a host does
        check(b.load(saved), name + ": loads");
        check(b.save() == saved, name + ": saves the same before it plays");
        b.activate();
        const Audio after = b.run(44100, {});
        check(after.finite() && after.peak(8000) > before.peak(8000) * 0.2 && after.peak(8000) > 0.005,
              name + ": sounds without an input, " + std::to_string(before.peak(8000)) + " and " + std::to_string(after.peak(8000)));
        check(b.save() == saved, name + ": saves the same after it played");

        Plugin c; // loaded while it runs
        c.activate();
        c.run(44100, music);
        check(c.load(saved), name + ": loads while running");
        c.run(8192, {});
        check(c.run(44100, {}).peak() > 0.005, name + ": sounds after loading while running");
        check(c.save() == saved, name + ": saves the same after loading while running");
        // Back to nothing.
        check(c.load(plain), name + ": the first state loads again");
        check(c.save() == plain, name + ": and is the same");

        if (mode == 0)
        {
            // Another rate
            Plugin d;
            check(d.load(saved), "loads for 48 kHz");
            d.activate(48000.0);
            check(d.run(48000, {}).peak(8000) > 0.005, "sounds at 48 kHz");
            // Damaged data changes nothing
            const std::vector<uint8_t> own = c.save();
            auto damaged = saved;
            const size_t audio = 3 + 12 * static_cast<size_t>(saved[1] | saved[2] << 8) + 1 + 23 + 48;
            damaged.at(audio) = 255;
            check(! c.load(damaged) && c.save() == own, "an invalid tape encoding cannot replace a working state");
            Rng rng{5};
            for (int i = 0; i < 60; ++i)
            {
                std::vector<uint8_t> bad(saved.begin(), saved.begin() + rng.below(static_cast<int>(saved.size())));
                check(! c.load(bad) && c.save() == own, "a state cut short is refused");
            }
            for (int i = 0; i < 200; ++i)
            {
                std::vector<uint8_t> bad = saved;
                bad[static_cast<size_t>(rng.below(600))] ^= static_cast<uint8_t>(1 + rng.below(255));
                if (c.load(bad)) // some bytes are free to change
                    check(c.run(2048, music).finite(), "a changed state still runs");
            }
            check(c.load(own), "back");
        }
        {
            // A project that holds a recording, and before a block has played another one that holds none.
            Plugin d;
            d.activate();
            check(d.load(saved) && d.load(plain), name + ": two loads in a row");
            check(d.run(44100, {}).peak() == 0.0, name + ": what was loaded last is what plays");
        }
        if (mode == 2)
        {
            // Recall a memory into another mode, from the panel.
            c.load(saved);
            c.set("Freeze", 0.0);
            c.set("Mode", 1.0);
            c.set("Buffer", 1.0);
            c.run(44100, music);
            c.screen->on_open(c.p, kW, kH);
            tap(c, 600, 180);
            c.run(4096, {});
            check(c.value("Mode") == 2.0 && c.value("Freeze") == 1.0 && c.value("Buffer") == 3.0, "a memory brings its mode with it");
            check(c.run(44100, {}).peak() > 0.005, "a memory sounds");
        }
    }
}

// What a project keeps, whatever the host does around it; and a host with larger blocks than the SP-16's.
void testHosts()
{
    // The length of the first recording in a state.
    const auto frames = [](const std::vector<uint8_t>& state) {
        const size_t at = 3 + 12 * static_cast<size_t>(state[1] | state[2] << 8) + 1 + 11;
        int32_t n = 0;
        if (state.size() >= at + 4)
            std::memcpy(&n, &state[at], 4);
        return n;
    };
    {
        Plugin mono;
        mono.set("Buffer", 5.0);
        mono.set("Channels", 1.0);
        mono.activate();
        mono.run(32 * 44100, [](int64_t f, float& l, float& r) { l = r = (f & 64) ? 0.2f : -0.2f; });
        mono.set("Freeze", 1.0);
        mono.run(4410, {});
        const auto tape = mono.save();
        check(frames(tape) > 31 * 44100, "a full mono tape holds nearly 32 seconds");
        Plugin restored;
        check(restored.load(tape), "load the full mono tape");
        restored.activate();
        restored.run(4410, {});
        check(restored.save() == tape, "a full mono tape survives project reload");
    }
    Plugin a;
    a.set("Freeze", 0.0);
    a.set("Buffer", 5.0); // 16 seconds
    a.activate();
    a.run(44100 * 8, music);
    a.set("Freeze", 1.0);
    a.run(4410, music);
    const auto long8 = a.save();
    check(frames(long8) > 8 * 44100 - 64, "eight seconds are saved: " + std::to_string(frames(long8)));
    check(long8.size() < 8 * 44100 * 3, "and packed: " + std::to_string(long8.size()) + " bytes");
    // A memory of what is frozen costs next to nothing more.
    a.screen->on_open(a.p, kW, kH);
    tap(a, 600, 180);
    const auto twice = a.save();
    check(twice.size() < long8.size() + 200 && twice.size() > long8.size(), "the same recording is written once: " + std::to_string(twice.size()));
    // Loaded into one that holds something else, and saved before it is active again
    Plugin b;
    b.activate();
    b.run(44100, music);
    b.deactivate();
    check(b.load(long8), "it loads");
    check(b.save() == long8, "what was loaded is saved, not what was there before");
    b.activate();
    b.p->reset(b.p);
    b.p->reset(b.p);
    b.run(4410, {});
    check(b.save() == long8, "and after it has been put on the tape");
    b.deactivate();
    b.activate();
    b.p->reset(b.p);
    b.p->reset(b.p);
    b.run(4410, {});
    check(b.save() == long8, "and when the host starts it again");
    b.deactivate();
    b.activate(48000.0);
    b.run(4800, {});
    check(b.save() == long8, "another sample rate changes nothing of what is saved");
    b.screen->on_open(b.p, kW, kH);
    tap(b, 600, 180); // a memory of what is on the tape now
    const double kept = static_cast<double>(frames(b.save())) / static_cast<double>(frames(long8));
    check(std::fabs(kept - 48000.0 / 44100.0) < 0.01, "all of it at another sample rate: " + std::to_string(kept));
    // A state without a recording takes a waiting one back.
    Plugin d;
    const auto plain = d.save();
    b.load(long8);
    b.load(plain);
    b.run(4800, {});
    check(b.value("Freeze") < 0.5 && b.save().size() < 10000, "a state without a recording is loaded clean");

    Plugin x, y;
    x.activate();
    y.active = y.p->activate(y.p, 44100.0, 1, 1024);
    const Audio small = x.run(44100, music), large = y.run(44100, music, {}, {1024, 333});
    check(small.l == large.l && small.r == large.r, "larger blocks sound the same");
}

void testSleep()
{
    Plugin p;
    p.activate();
    Audio a = p.run(44100, {});
    check(a.firstSleep >= 0 && a.firstSleep < 44100 / 2 && a.peak() == 0.0, "sleeps when nothing ever sounded");
    p.set("Reverb", 0.3);
    p.run(44100 * 2, music);
    a = p.run(44100 * 40, {});
    check(a.peak(0, 20000) > 0.001 && a.firstSleep > 0, "rings out and sleeps, at " + std::to_string(a.firstSleep));
    a = p.run(44100, music);
    check(a.peak() > 0.05, "wakes with the input");
    p.set("Freeze", 1.0);
    p.run(8192, {});
    a = p.run(44100 * 12, {});
    check(a.sleeps == 0 && a.peak(44100 * 10) > 0.003, "a frozen tape plays on");
    // An instrument track without an input: silent until a note plays the waves.
    Plugin q(SIXTEEN_INPUT_EXTERNAL);
    q.preset("wave-plucks");
    q.activate();
    a = q.run(44100, {});
    check(a.firstSleep >= 0 && a.peak() == 0.0, "an instrument track is silent without notes");
    a = q.run(44100 * 12, {}, {note(100, CLAP_EVENT_NOTE_ON, 60, 1), note(12000, CLAP_EVENT_NOTE_OFF, 60, 1)});
    check(a.peak(0, 100) == 0.0 && a.peak(100, 14000) > 0.05 && a.asleep, "a note plays the waves, then it sleeps");
    // A dual-purpose plug-in can pass audio with transport stopped. Check note release separately
    // on both instrument routes, with silent input and events away from block boundaries.
    for (int route : {int(SIXTEEN_INPUT_NONE), int(SIXTEEN_INPUT_EXTERNAL)})
        for (const char* key : {"default", "wave-cloud", "wave-plucks"})
        {
            Plugin instrument(route);
            const std::string name = std::string(key) + " on route " + std::to_string(route);
            if (std::strcmp(key, "default") != 0)
                check(instrument.preset(key), "load " + name);
            instrument.playing = false;
            instrument.activate();
            check(instrument.run(44100, {}).peak() == 0.0, "quiet before the note, " + name);
            const Audio sound = instrument.run(44100 * 20, {}, {note(73, CLAP_EVENT_NOTE_ON, 60, 1), note(44047, CLAP_EVENT_NOTE_OFF, 60, 1)});
            check(sound.finite() && sound.peak(0, 73) == 0.0 && sound.peak(73, 44047) > 0.001, "note with transport stopped, " + name);
            check(sound.peak(44100 * 19) == 0.0 && sound.asleep, "release with transport stopped, " + name);
        }
    // A track that is silent costs nothing, even while the song turns its knobs.
    Plugin t;
    t.activate();
    t.run(44100, music);
    t.run(44100 * 40, {});
    std::vector<Timed> turns;
    for (int i = 0; i < 689; ++i)
        for (const char* knob : {"Time", "Size", "Density", "Shape", "Feedback", "Mix", "Reverb", "Pitch"})
            turns.push_back(setParam(i * 64 + 5, t.id(knob), 0.3 + 0.0005 * i));
    a = t.run(689 * 64, {}, turns);
    check(a.sleeps == 689 && a.peak() == 0.0, "turned knobs do not wake a silent track: asleep in " + std::to_string(a.sleeps) + " of 689 blocks");
    check(std::fabs(t.value("Time") - (0.3 + 0.0005 * 688)) < 1e-6, "but their values arrive");
}

// The project is saved again and again while it is worked on. A frozen recording is packed once, not each time.
void testSaves()
{
    using Clock = std::chrono::steady_clock;
    Plugin p;
    p.activate();
    p.set("Mix", 1.0);
    p.run(44100 * 5, music);
    double first = 1e9, later = 1e9, recalled = 1e9;
    const auto timed = [](Plugin& of, std::vector<uint8_t>& bytes) {
        const auto from = Clock::now();
        bytes = of.save();
        return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    };
    std::vector<uint8_t> bytes;
    for (int turn = 0; turn < 4; ++turn)
    {
        p.set("Freeze", 0.0);
        p.run(44100, music);
        p.set("Freeze", 1.0);
        p.run(8192, music);
        first = std::min(first, timed(p, bytes));
        for (int mode = 1; mode < 5; ++mode)
        {
            p.set("Mode", mode);
            p.run(8192, music);
            later = std::min(later, timed(p, bytes));
        }
        p.set("Mode", 0.0);
        p.run(8192, music);
    }
    Plugin q;
    q.activate();
    for (int turn = 0; turn < 4; ++turn)
    {
        check(q.load(bytes), "a frozen project loads");
        q.run(8192, music);
        std::vector<uint8_t> again;
        recalled = std::min(recalled, timed(q, again));
    }
    check(bytes.size() > 100000 && later < 0.6 * first && recalled < 0.6 * first,
          "a frozen recording is packed once: " + std::to_string(first) + " ms, after MODE " + std::to_string(later) + ", loaded " + std::to_string(recalled));
}

// What a plug-in asks of its host costs the whole host, not only its own track: nothing while it only plays, and as little
// as possible while it is used.
void testHostCalls()
{
    Plugin p;
    p.activate();
    p.set("Reverb", 0.4);
    p.set("Mod Shape", 1.0);
    p.run(44100, music);
    for (int mode = 0; mode < 6; ++mode)
    {
        p.set("Mode", mode);
        p.run(44100, music, {note(1000, CLAP_EVENT_NOTE_ON, 60, 1), note(30000, CLAP_EVENT_NOTE_OFF, 60, 1)});
        p.host.forget();
        p.out.clear();
        std::vector<Timed> turns;
        for (int i = 0; i < 200; ++i) // the host's own knob or automation
            turns.push_back(setParam(i * 400, p.id("Time"), 0.2 + 0.003 * i));
        p.run(44100 * 4, music, turns);
        check(p.host.calls() <= 1 && p.out.empty(), "playing with the page closed asks nothing of the host: " + std::to_string(p.host.calls()) +
                                                       " calls, " + std::to_string(p.out.size()) + " events in mode " + std::to_string(mode));
    }
    // With the page open: pictures, at most thirty a second, and nothing else.
    p.screen->on_open(p.p, kW, kH);
    Picture picture;
    auto s = picture.surface();
    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
    p.host.forget();
    for (int i = 0; i < 240; ++i) // four seconds of a 60 Hz screen
    {
        p.run(735, music);
        p.screen->render(p.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
    }
    check(p.host.redraws > 60 && p.host.redraws <= 121 && p.host.calls() == p.host.redraws,
          "the open page asks for pictures only: " + std::to_string(p.host.redraws) + " in four seconds, " + std::to_string(p.host.calls()) + " calls");
    // Silent: none at all once the sound has gone.
    p.run(44100 * 60, {});
    p.host.forget();
    for (int i = 0; i < 240; ++i)
    {
        p.run(735, {});
        p.screen->render(p.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
    }
    check(p.host.calls() == 0, "silent, it asks nothing of the host: " + std::to_string(p.host.calls()) + " calls");
    // A drag on the page changes the state once, when the finger lifts.
    int drags = 0;
    for (int y = 40; y < kH && drags == 0; y += 12)
        for (int x = 20; x < kW && drags == 0; x += 20)
        {
            p.host.forget();
            p.out.clear();
            p.screen->touch(p.p, SIXTEEN_TOUCH_DOWN, x, y);
            for (int k = 1; k <= 20; ++k)
            {
                p.screen->touch(p.p, SIXTEEN_TOUCH_MOVE, x + 4 * k, y);
                p.run(735, {});
            }
            const int during = p.host.dirty;
            p.screen->touch(p.p, SIXTEEN_TOUCH_UP, x + 80, y);
            p.run(735, {});
            int values = 0;
            for (const Event& e : p.out)
                values += e.header.type == CLAP_EVENT_PARAM_VALUE;
            if (values < 10)
                continue; // not something to drag
            ++drags;
            check(during == 0 && p.host.dirty >= 1 && p.host.dirty <= 2, "a drag marks the state when it ends, once for each control under it: " + std::to_string(during) + " while it moves, " + std::to_string(p.host.dirty) + " in all");
        }
    check(drags == 1, "there is something to drag on the page");
}

using measure::tone;

// The strongest pitch, as a key.
double strongest(const std::vector<float>& x, size_t from, size_t to)
{
    return 36.0 + 0.05 * measure::strongest(x, from, to, 440.0 * std::pow(2.0, (36.0 - 69.0) / 12.0), 5.0, 0, 1080);
}

// SOURCE on AUTO. DriftOS gives an instrument track a live input whether or not something is plugged in.
void testSource()
{
    const Source sine = [](int64_t t, float& l, float& r) { l = r = 0.4f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(t) / 44100.0)); };
    const Source hiss = [](int64_t t, float& l, float& r) { l = r = 0.0005f * static_cast<float>((t * 7919 % 211) - 105) / 105.0f; };
    const auto down = note(0, CLAP_EVENT_NOTE_ON, 60, 1), up = note(30000, CLAP_EVENT_NOTE_OFF, 60, 1);
    for (const int route : {static_cast<int>(SIXTEEN_INPUT_EXTERNAL), static_cast<int>(SIXTEEN_INPUT_NONE), -1})
        for (const bool noisy : {false, true})
        {
            Plugin p(route);
            p.activate();
            const std::string name = "route " + std::to_string(route) + (noisy ? " with hiss" : "");
            check(p.run(22050, noisy ? hiss : Source{}).peak() < 0.002, name + ": quiet before a note");
            const Audio a = p.run(44100, noisy ? hiss : Source{}, {down, up});
            check(a.peak(2000, 30000) > 0.03, name + ": a note plays the waves, " + std::to_string(a.peak(2000, 30000)));
        }
    {
        Plugin p(SIXTEEN_INPUT_EXTERNAL);
        p.set("Source", 2.0);
        p.activate();
        check(p.run(44100, {}).peak() == 0.0, "SOURCE on WAVES does not drone on an instrument track");
        Plugin q(SIXTEEN_INPUT_TRACK);
        q.set("Source", 2.0);
        q.activate();
        check(q.run(44100, {}).peak() > 0.01, "as an effect the waves sound by themselves");
        Plugin e(SIXTEEN_INPUT_TRACK);
        e.activate();
        check(e.run(44100, {}, {down}).peak() == 0.0, "an effect on a silent track stays silent");
    }
    // Sound on the live input takes over, and ten seconds without it bring the waves back.
    Plugin p(SIXTEEN_INPUT_EXTERNAL);
    p.set("Mix", 1.0);
    p.set("Size", 0.8);
    p.set("Density", 0.8);
    p.activate();
    p.run(44100 * 3, sine);
    Audio a = p.run(30000, sine, {down});
    double at220 = tone(a.l, 8000, 30000, 220.0), at262 = tone(a.l, 8000, 30000, 261.63);
    check(at220 > 0.02 && at220 > 4.0 * at262, "notes play the live input: " + std::to_string(at220) + " " + std::to_string(at262));
    // A frozen recording keeps playing under the notes, however long the input is silent, and after the project is loaded.
    p.set("Freeze", 1.0);
    p.run(44100 * 12, {}, {note(0, CLAP_EVENT_NOTE_OFF, 60, 1)});
    a = p.run(30000, {}, {down});
    at220 = tone(a.l, 8000, 30000, 220.0), at262 = tone(a.l, 8000, 30000, 261.63);
    check(at220 > 0.02 && at220 > 4.0 * at262, "notes play a frozen recording: " + std::to_string(at220) + " " + std::to_string(at262));
    const auto saved = p.save();
    {
        Plugin q(SIXTEEN_INPUT_EXTERNAL);
        check(q.load(saved), "loads");
        q.activate();
        q.run(8192, {});
        a = q.run(30000, {}, {down});
        at220 = tone(a.l, 8000, 30000, 220.0), at262 = tone(a.l, 8000, 30000, 261.63);
        check(at220 > 0.02 && at220 > 4.0 * at262, "also from a saved project: " + std::to_string(at220) + " " + std::to_string(at262));
        check(q.save() == saved, "which is saved the same again");
    }
    p.set("Freeze", 0.0);
    p.set("Time", 0.0); // the first wave of the bank, a sine
    p.run(44100 * 12, {}, {note(0, CLAP_EVENT_NOTE_OFF, 60, 1)});
    a = p.run(30000, {}, {down});
    at220 = tone(a.l, 8000, 30000, 220.0), at262 = tone(a.l, 8000, 30000, 261.63);
    check(at262 > 0.02 && at262 > 4.0 * at220, "then the waves come back: " + std::to_string(at262) + " " + std::to_string(at220));

}

// The waves follow the keys in every mode, also frozen and from a saved project.
void testKeys()
{
    for (int mode = 0; mode < 6; ++mode)
    {
        if (! mine())
            continue;
        const std::string name = "mode " + std::to_string(mode);
        Plugin w(SIXTEEN_INPUT_EXTERNAL);
        w.set("Mode", mode);
        w.set("Mix", 1.0);
        w.set("Reverb", 0.0);
        w.set("Time", mode == 1 ? 0.1 : 0.0);
        w.set("Density", mode == 1 ? 0.1 : mode == 5 ? 0.5 : mode == 0 || mode == 2 ? 0.9 : 0.0);
        w.set("Size", 0.5);
        w.set("Shape", 0.5);
        w.activate();
        const auto heard = [&](Plugin& q, int key) {
            const Audio x = q.run(44100, {}, {note(0, CLAP_EVENT_NOTE_ON, key, 5), note(44000, CLAP_EVENT_NOTE_OFF, key, 5)});
            const double at = strongest(x.l, 20000, 44000);
            // The two-headed shifter of the delay only reaches multiples of its window's rate.
            check(x.peak(20000, 44000) > 0.02 && std::fabs(at - key) < (mode == 1 ? 3.0 : 1.1), name + ", key " + std::to_string(key) + " sounds at " + std::to_string(at) + ", peak " + std::to_string(x.peak(20000, 44000)));
        };
        for (const int key : {55, 64})
        {
            heard(w, key);
            w.run(44100 * 5, {});
        }
        w.run(44100 * 5, {}, {note(0, CLAP_EVENT_NOTE_ON, 55, 6)});
        w.set("Freeze", 1.0);
        w.run(22050, {}, {note(20000, CLAP_EVENT_NOTE_OFF, 55, 6)});
        Plugin v(SIXTEEN_INPUT_EXTERNAL);
        check(v.load(w.save()), name + ": loads frozen waves");
        v.activate();
        v.run(22050, {});
        for (const int key : {55, 62})
        {
            heard(w, key);
            heard(v, key);
        }
        check(v.save() == w.save(), name + ": saved the same again");
    }
}

// A host that says nothing: an effect without notes behaves as on a DriftOS track.
void testSilentHost()
{
    Plugin x(-1), y(SIXTEEN_INPUT_TRACK);
    x.activate();
    y.activate();
    const Audio xa = x.run(44100 * 3, music), ya = y.run(44100 * 3, music);
    check(xa.l == ya.l && xa.r == ya.r, "a host that does not say gets the same effect");
}

// STOP pressed twice. The first one lets the notes go, the second one chokes them, and then nothing sounds any more: not the
// note, not what is on the tape, not the reverb, and not what FREEZE holds. The way down takes three milliseconds and one
// block, without a click.
void testStops()
{
    constexpr int kSoon = 160;       // frames
    constexpr double kDust = 1e-12; // of the spectra, -240 dB
    uint32_t dice = 7;
    auto roll = [&](int n) {
        dice = dice * 1664525u + 1013904223u;
        return static_cast<int>((dice >> 8) % static_cast<uint32_t>(n));
    };
    for (int turn = 0; turn < 2; ++turn)
        for (int mode = 0; mode < 6; ++mode)
            for (int frozen = 0; frozen < 2; ++frozen)
                for (int way = 0; way < 3; ++way) // the waves by notes, a live input, an effect
                    for (int trigger = 0; trigger < 3; ++trigger)
                        {
                            const int character = roll(4), at = roll(3) == 0 ? 0 : roll(64), between = roll(20) * 64, feedback = roll(3);
                            const bool blocks = roll(2) != 0, wet = roll(2) != 0, byId = roll(2) != 0, pitched = roll(2) != 0;
                            const int kWhile = mode == 4 ? 44100 * 5 : 44100 * 2; // the longest loops need it to come round
                            const int later = mode == 3 || mode == 4 ? 44100 * 10 : kWhile; // the silence in between has to go by first
                            if (! mine())
                                continue;
                            const std::string name = "mode " + std::to_string(mode) + (frozen ? " with FREEZE" : "")
                                                     + (way == 0 ? ", waves" : way == 1 ? ", live input" : ", effect") + ", trigger "
                                                     + std::to_string(trigger) + (wet ? ", reverb" : "") + (byId ? ", by id" : "")
                                                     + ", character " + std::to_string(character) + ", feedback " + std::to_string(feedback) + (pitched ? ", pitched" : "");
                            const Source source = way == 0 ? Source() : Source(music);
                            const std::vector<int> sizes = blocks ? std::vector<int>{64} : std::vector<int>{17, 64, 1, 40};
                            Plugin p(way == 2 ? SIXTEEN_INPUT_TRACK : SIXTEEN_INPUT_EXTERNAL);
                            p.set("Mode", mode);
                            p.set("Mix", 1.0);
                            p.set("Density", 0.8);
                            p.set("Size", 0.6);
                            p.set("Reverb", wet ? 0.8 : 0.0);
                            p.set("Feedback", 0.5 * feedback);
                            p.set("Trigger", trigger);
                            p.set("Character", character);
                            p.set("Pitch", pitched ? 7.0 : 0.0);
                            p.activate();
                            const double loudest = p.run(kWhile, source, {note(0, CLAP_EVENT_NOTE_ON, 60, 5)}, sizes).peak();
                            if (frozen)
                                p.set("Freeze", 1.0);
                            const Audio before = p.run(24000, source, {}, sizes);
                            p.playing = false;
                            if (! byId)
                                p.run(between, {}, {note(0, CLAP_EVENT_NOTE_OFF, -1, -1, 0.0, -1)}, sizes);
                            const Audio a = p.run(turn == 0 ? 44100 : 44100 * 6, {}, {byId ? note(at, CLAP_EVENT_NOTE_CHOKE, 60, 5) : note(at, CLAP_EVENT_NOTE_CHOKE, -1, -1, 0.0, -1)}, sizes);
                            check(loudest > 0.002, "it sounds before STOP, " + name + ": " + std::to_string(loudest));
                            // No step on the way down that is higher than those of the sound itself.
                            auto steps = [](const std::vector<float>& x, size_t from, size_t to) {
                                float m = 0.0f;
                                for (size_t i = from + 1; i < to; ++i)
                                    m = std::max(m, std::fabs(x[i] - x[i - 1]));
                                return m;
                            };
                            const auto cut = static_cast<size_t>(at);
                            if (byId)
                                check(steps(a.l, 0, cut + kSoon) <= 2.0f * steps(before.l, 0, before.l.size()) + 0.002f
                                          && std::fabs(a.l[0] - before.l.back()) <= 2.0f * steps(before.l, 0, before.l.size()) + 0.002f,
                                      "without a click, " + name + ": " + std::to_string(steps(a.l, 0, cut + kSoon)) + " after " + std::to_string(steps(before.l, 0, before.l.size())));
                            check(a.peak(static_cast<size_t>(at + kSoon)) < kDust, "STOP twice silences " + name + ": " + std::to_string(before.peak()) + " before, "
                                                                                      + std::to_string(a.peak(static_cast<size_t>(at + kSoon))) + " after 4 ms");
                            // What comes after that is as it was before: a note, the song or SEED bring the sound back.
                            if (frozen && roll(2) == 0)
                            {
                                p.set("Freeze", 0.0);
                                check(p.run(44100, {}, {}, sizes).peak() < kDust, "and it stays silent when FREEZE is let go, " + name);
                                check(p.run(kWhile, source, {note(0, CLAP_EVENT_NOTE_ON, 64, 6)}, sizes).peak() > 0.002, "and then plays, " + name);
                            }
                            else if (frozen && trigger == 0)
                            {
                                p.playing = true;
                                check(p.run(kWhile, {}, {}, sizes).peak() > 0.002, "the song brings back what is frozen, " + name);
                            }
                            else
                            {
                                p.playing = roll(2) != 0;
                                check(p.run(later, frozen ? Source() : source, {note(5, CLAP_EVENT_NOTE_ON, 64, 6)}, sizes).peak() > 0.002, "the next note plays, " + name);
                            }
                        }
}

// A note that is choked before its first block is whole is never heard, and one that starts with the choke plays.
void testShortest()
{
    for (int mode = 0; mode < 6; ++mode)
        for (int after = 0; after < 2; ++after)
        {
            if (! mine())
                continue;
            Plugin p(SIXTEEN_INPUT_EXTERNAL);
            p.playing = false;
            p.set("Mode", mode);
            p.set("Mix", 1.0);
            p.activate();
            std::vector<Timed> events = {note(67, CLAP_EVENT_NOTE_ON, 60, 5), note(73, CLAP_EVENT_NOTE_CHOKE, -1, -1, 0.0, -1)};
            if (after)
                events.push_back(note(73, CLAP_EVENT_NOTE_ON, 64, 6));
            const double peak = p.run(44100 * 5, {}, events).peak();
            check(after ? peak > 0.002 : peak < 1e-12, "a note of six frames, mode " + std::to_string(mode) + (after ? ", and one after it: " : ": ") + std::to_string(peak));
        }
}

// While the song plays, a choke ends the notes. What FREEZE holds is no note and sounds on: a pad of the same choke group,
// or BYPASS, must not end it for good.
void testChokes()
{
    for (int mode = 0; mode < 6; ++mode)
        for (int frozen = 0; frozen < 2; ++frozen)
        {
            if (! mine())
                continue;
            const std::string name = std::to_string(mode) + (frozen ? " with FREEZE" : "");
            Plugin p(SIXTEEN_INPUT_EXTERNAL);
            p.set("Mode", mode);
            p.set("Reverb", 0.5);
            p.set("Mix", 1.0);
            p.set("Density", 0.8);
            p.set("Size", 0.6);
            p.set("Feedback", 0.5);
            p.activate();
            p.run(30000, music, {note(0, CLAP_EVENT_NOTE_ON, 60, 5)});
            if (frozen)
                p.set("Freeze", 1.0);
            p.run(20000, music, {});
            const Audio a = p.run(44100 * 3, {}, {note(0, CLAP_EVENT_NOTE_CHOKE, 60, 5)});
            check(frozen ? a.peak(44100 * 2) > 0.002 : a.peak(160) < 1e-12, "a choke while the song plays, mode " + name + ": " + std::to_string(a.peak(160)));
        }
}

// STOP, FREEZE, a note and PLAY may all come at the same frame, in any order.
void testTogether()
{
    constexpr double kDust = 1e-12;
    const Timed choke = note(0, CLAP_EVENT_NOTE_CHOKE, -1, -1, 0.0, -1);
    auto start = [](Plugin& p, int mode, const Source& source, bool frozen) {
        p.set("Mode", mode);
        p.set("Mix", 1.0);
        p.set("Density", 0.8);
        p.set("Size", 0.6);
        p.set("Reverb", 0.4);
        p.set("Feedback", 0.7);
        p.activate();
        p.run(44100 * 2, source, {note(0, CLAP_EVENT_NOTE_ON, 60, 5)});
        if (frozen)
            p.set("Freeze", 1.0);
        check(p.run(22050, source).peak() > 0.002, "it sounds");
    };
    auto at = [](Timed t, int64_t frame) {
        t.at = frame;
        return t;
    };
    for (int mode = 0; mode < 6; ++mode)
        for (int order = 0; order < 2; ++order)
            for (int what = 0; what < 27; ++what)
            {
                if (! mine())
                    continue;
                const std::string name = " (mode " + std::to_string(mode) + ", order " + std::to_string(order) + ")";
                const bool waves = what == 6 || what == 7;
                Plugin p(waves ? SIXTEEN_INPUT_EXTERNAL : SIXTEEN_INPUT_TRACK);
                const Source source = waves ? Source() : Source(music);
                const Timed on = setParam(0, p.id("Freeze"), 1.0), off = setParam(0, p.id("Freeze"), 0.0), key = note(0, CLAP_EVENT_NOTE_ON, 64, 6);
                auto both = [&](const Timed& a, const Timed& b, int64_t frame = 7) {
                    return order == 0 ? std::vector<Timed>{at(a, frame), at(b, frame)} : std::vector<Timed>{at(b, frame), at(a, frame)};
                };
                if (what < 3)
                {
                    // Silenced, and then FREEZE is let go together with a note, PLAY or nothing: the recording is gone.
                    start(p, mode, source, true);
                    p.playing = false;
                    p.run(order == 0 ? 640 : 44100, {}, {choke});
                    p.playing = what == 1;
                    const double left = p.run(44100 * 3, {}, what == 0 ? both(off, key) : std::vector<Timed>{at(off, what == 1 ? 0 : 7)}).peak();
                    check(left < kDust, "what was silenced does not come back, " + std::to_string(what) + name + ": " + std::to_string(left));
                }
                else if (what == 3 || what == 4)
                {
                    // STOP as FREEZE is let go, or up to four blocks after that.
                    start(p, mode, source, true);
                    p.playing = what == 3;
                    const int64_t later = order == 0 ? 0 : 1 + 13 * mode;
                    const Audio a = p.run(44100 * 3, {}, what == 3 ? both(off, choke) : std::vector<Timed>{at(off, 0), at(choke, later)});
                    check(a.peak(320) < kDust, "STOP ends what FREEZE lets go, " + std::to_string(what) + name + ": " + std::to_string(a.peak(320)));
                }
                else if (what == 5)
                {
                    // STOP as FREEZE is pressed keeps the recording.
                    start(p, mode, source, false);
                    p.playing = false;
                    const Audio a = p.run(22050, {}, both(on, choke));
                    p.playing = true;
                    const double back = p.run(44100 * 4, {}).peak();
                    check(a.peak(320) < kDust && back > 0.002, "FREEZE and STOP" + name + ": " + std::to_string(a.peak(320)) + ", then " + std::to_string(back));
                }
                else if (waves)
                {
                    // FREEZE holds the waves that sound. They outlast a choke while the song plays, and come back with it.
                    start(p, mode, source, true);
                    p.playing = what == 6;
                    const Audio a = p.run(44100 * 2, {}, {order == 0 ? choke : note(0, CLAP_EVENT_NOTE_CHOKE, 60, 5)});
                    p.playing = true;
                    const double back = p.run(44100 * 3, {}).peak();
                    check((what == 6) == (a.peak(22050) > 0.002) && back > 0.002, "frozen waves, " + std::to_string(what) + name + ": " + std::to_string(a.peak(22050)) + ", then " + std::to_string(back));
                }
                else if (what == 8)
                {
                    // The clock on the right output ends as well.
                    p.set("Right Out", 1.0);
                    start(p, mode, source, order == 1);
                    p.playing = false;
                    const Audio a = p.run(44100 * 3, {}, {choke});
                    p.playing = true;
                    const double back = p.run(44100, music).peak();
                    check(a.peak(320) < kDust && back > 0.002, "no triggers after STOP" + name + ": " + std::to_string(a.peak(320)) + ", then " + std::to_string(back));
                }
                else if (what == 9)
                {
                    // A host may reset, or start the plug-in again, at another rate too.
                    start(p, mode, source, true);
                    p.playing = false;
                    p.run(order == 0 ? 70 : 44100, {}, {choke});
                    p.p->reset(p.p);
                    double left = p.run(44100, {}).peak(320);
                    p.deactivate();
                    p.activate(order == 0 ? 44100.0 : 48000.0);
                    left = std::max(left, p.run(44100, {}).peak());
                    p.playing = true;
                    const double back = p.run(44100 * 4, {}).peak();
                    check(left < kDust && back > 0.002, "a reset wakes nothing" + name + ": " + std::to_string(left) + ", then " + std::to_string(back));
                }
                else if (what == 10)
                {
                    // A host that does not say where the song is
                    p.tellsBeats = false;
                    start(p, mode, source, true);
                    const double on1 = p.run(44100 * 3, {}, {choke}).peak(44100);
                    p.playing = false;
                    const double off1 = p.run(44100, {}, {choke}).peak(320);
                    p.playing = true;
                    const double back = p.run(44100 * 3, {}).peak();
                    check(on1 > 0.002 && off1 < kDust && back > 0.002, "without a place in the song" + name + ": " + std::to_string(on1) + ", " + std::to_string(off1) + ", " + std::to_string(back));
                }
                else if (what == 11)
                {
                    // Silenced it takes no time, and is there when the song starts, which wakes no plug-in that sleeps.
                    start(p, mode, source, order == 1);
                    p.playing = false;
                    const Audio a = p.run(44100 * 4, {}, {choke});
                    check(order == 1 ? a.sleeps == 0 : a.firstSleep >= 0 && a.firstSleep < 8820, "it rests" + name + ": " + std::to_string(a.sleeps) + " from " + std::to_string(a.firstSleep));
                }
                else if (what == 12)
                {
                    // A memory, or a recording in a project, is heard at once.
                    start(p, mode, source, true);
                    const auto kept = p.save();
                    p.playing = false;
                    p.run(order == 0 ? 640 : 44100, {}, {choke});
                    check(p.load(kept), "load");
                    const double back = p.run(44100 * 4, {}).peak();
                    check(back > 0.002, "a recording that arrives is heard" + name + ": " + std::to_string(back));
                }
                else if (what == 15)
                {
                    // A note, or SEED, that STOP cuts off right away wakes nothing.
                    start(p, mode, source, true);
                    p.playing = false;
                    p.run(order == 0 ? 640 : 44100, {}, {choke});
                    const double left = p.run(44100 * 2, {}, {at(key, 3), at(choke, 9)}).peak(320);
                    check(left < kDust, "a note cut off by STOP wakes nothing" + name + ": " + std::to_string(left));
                }
                else if (what == 18)
                {
                    // While the song plays and grains start by hand only
                    if (mode != 0)
                        continue;
                    start(p, mode, source, true);
                    p.set("Trigger", 2.0);
                    p.set("Reverb", 0.0);
                    p.set("Feedback", 0.0);
                    p.run(44100 * 6, {});
                    const double left = p.run(44100, {}, {at(key, 3), at(choke, order == 0 ? 3 : 9)}).peak(320);
                    const double next = p.run(44100, {}, {at(key, 3)}).peak();
                    check(left < kDust && next > 0.002, "nor starts a grain" + name + ": " + std::to_string(left) + ", then " + std::to_string(next));
                }
                else if (what == 16)
                {
                    // A reset before the block that STOP came in is over
                    for (int64_t n = 1; n < 40; n += 6)
                    {
                        Plugin q;
                        start(q, mode, source, true);
                        q.playing = order == 1;
                        q.run(n, {}, {choke}, {static_cast<int>(n)});
                        q.p->reset(q.p);
                        const double left = q.run(44100 * 2, {}).peak(320);
                        check((order == 1) == (left > 0.002), "a reset right after STOP" + name + ", " + std::to_string(n) + " frames: " + std::to_string(left));
                    }
                }
                else if (what == 17)
                {
                    // The page of a silenced Cirrus stands still, and shows nothing that sounds.
                    start(p, mode, source, true);
                    p.screen->on_open(p.p, kW, kH);
                    Picture picture;
                    auto surface = picture.surface();
                    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
                    uint32_t ms = 1000;
                    auto pass = [&](int pictures, bool whole = false) {
                        for (int i = 0; i < pictures; ++i)
                        {
                            p.run(735, {});
                            surface.now_ms = ms += 17;
                            p.screen->render(p.p, &surface, whole, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                        }
                    };
                    pass(60);
                    p.playing = false;
                    p.run(order == 0 ? 64 : 44100, {}, {choke});
                    if (order == 1) // opened while it rests
                    {
                        p.screen->on_close(p.p);
                        p.run(44100, {});
                        p.screen->on_open(p.p, kW, kH);
                    }
                    pass(360);
                    p.host.forget();
                    pass(60);
                    check(p.host.redraws == 0, "the page of a silenced Cirrus stands still" + name + ": " + std::to_string(p.host.redraws));
                    // Nothing on it depends on when STOP came.
                    Picture first = picture;
                    pass(1, true);
                    int x = 0, y = 0;
                    check(picture.same(first, &x, &y), "and is whole" + name + ", at " + std::to_string(x) + "," + std::to_string(y));
                }
                else if (what == 19)
                {
                    // Silenced, started again at another rate, and then FREEZE is let go: the recording is gone.
                    start(p, mode, source, true);
                    p.playing = false;
                    p.run(44100, {}, {choke});
                    p.deactivate();
                    p.activate(48000.0);
                    double left = p.run(44100, {}).peak();
                    p.playing = order == 0;
                    left = std::max(left, p.run(44100 * 3, {}, order == 0 ? std::vector<Timed>{at(off, 0)} : std::vector<Timed>{at(off, 0), at(key, 640)}).peak());
                    check(left < kDust, "nor does it at another rate" + name + ": " + std::to_string(left));
                }
                else if (what == 20)
                {
                    // What sounds by itself stays silent after a reset, and when it is chosen in the silence.
                    if (order == 0)
                    {
                        p.set("Source", 2.0);
                        p.set("Right Out", 1.0);
                    }
                    p.set("Mode", mode);
                    p.set("Mix", 1.0);
                    p.activate();
                    p.run(44100 * 2, music);
                    p.playing = false;
                    double left = p.run(44100 * 2, {}, {choke}).peak(320);
                    if (order == 0)
                        p.p->reset(p.p);
                    left = std::max(left, p.run(44100 * 2, {}, order == 0 ? std::vector<Timed>{} : std::vector<Timed>{setParam(7, p.id("Right Out"), 1.0), setParam(9000, p.id("Source"), 2.0)}).peak());
                    p.playing = true;
                    const double back = p.run(44100 * 2, {}).peak();
                    check(left < kDust && back > 0.002, "waves and triggers wait for the song" + name + ": " + std::to_string(left) + ", then " + std::to_string(back));
                }
                else if (what == 21)
                {
                    // A reset, or a start at another rate, before the block that STOP came in is over. Without FREEZE too.
                    for (int64_t n = 1; n < 40; n += 6)
                    {
                        Plugin q;
                        start(q, mode, source, order == 1);
                        q.playing = false;
                        q.run(n, {}, {choke}, {static_cast<int>(n)});
                        if (order == 0)
                            q.p->reset(q.p);
                        else
                        {
                            q.deactivate();
                            q.activate(48000.0);
                        }
                        const double left = q.run(44100 * 2, {}).peak();
                        check(left < kDust, "a new start right after STOP" + name + ", " + std::to_string(n) + " frames: " + std::to_string(left));
                    }
                }
                else if (what == 22)
                {
                    // Waves that are chosen in the silence are there when the song starts.
                    p.set("Mode", mode);
                    p.set("Mix", 1.0);
                    p.activate();
                    p.run(44100 * 2, music);
                    p.playing = false;
                    p.run(44100, {}, {choke});
                    p.set("Source", 2.0);
                    const double left = p.run(order == 0 ? 640 : 44100, {}).peak();
                    p.playing = true;
                    const double back = p.run(44100 * 2, {}).peak();
                    check(left < kDust && back > 0.002, "waves chosen in the silence" + name + ": " + std::to_string(left) + ", then " + std::to_string(back));
                }
                else if (what == 23)
                {
                    // Started twice before it plays again
                    start(p, mode, source, true);
                    p.playing = false;
                    p.run(44100, {}, {choke});
                    p.deactivate();
                    p.activate(48000.0);
                    p.deactivate();
                    p.activate(order == 0 ? 44100.0 : 96000.0);
                    const double left = p.run(44100 * 2, {}).peak();
                    p.playing = true;
                    const double back = p.run(44100 * 4, {}).peak();
                    check(left < kDust && back > 0.002, "started twice" + name + ": " + std::to_string(left) + ", then " + std::to_string(back));
                }
                else if (what == 24)
                {
                    // The page shows no recording that is gone: it looks like that of a Cirrus that never heard one.
                    Picture shown[2];
                    for (int fresh = 0; fresh < 2; ++fresh)
                    {
                        Plugin q;
                        q.set("Mode", mode);
                        q.activate();
                        auto surface = shown[fresh].surface();
                        sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
                        uint32_t ms = 1000;
                        auto pass = [&](int pictures) {
                            for (int i = 0; i < pictures; ++i)
                            {
                                // Like a host: a picture before the sound that follows, and then only those that are asked for.
                                surface.now_ms = ms += 17;
                                if (i == 0 || q.host.redraws > 0)
                                {
                                    q.host.redraws = 0;
                                    q.screen->render(q.p, &surface, i == 0, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                                }
                                q.run(735, {});
                            }
                        };
                        if (order == 0)
                            q.screen->on_open(q.p, kW, kH);
                        q.playing = false;
                        if (fresh == 0)
                        {
                            q.playing = true;
                            q.run(44100 * 3, music);
                            q.set("Freeze", 1.0);
                            q.run(22050, music);
                            if (order == 0)
                                pass(3);
                            q.playing = false;
                            if (order == 1)
                                q.set("Freeze", 0.0);
                        }
                        q.run(44100 * 2, {}, {choke});
                        if (order == 0)
                            pass(300);
                        q.set("Freeze", 0.0);
                        if (order == 1) // a host that let it sleep has to be asked, and the first block must not send it back to sleep
                        {
                            const bool slept = q.run(22050, {}).sleeps > 0;
                            q.host.forget();
                            q.screen->on_open(q.p, kW, kH);
                            const int asked = q.host.wakes;
                            check(slept && asked > 0 && q.run(64, {}).sleeps == 0, "an opened page wakes it" + name);
                        }
                        pass(400);
                    }
                    int x = 0, y = 0; // the high clouds, above row 60, drift while something sounds
                    check(shown[0].same(shown[1], &x, &y, 60), "no picture of what is gone" + name + ", at " + std::to_string(x) + "," + std::to_string(y));
                }
                else if (what == 25)
                {
                    // The hiss of an open input starts nothing that sounds by itself. A sound does.
                    p.set("Right Out", 1.0);
                    start(p, mode, source, false);
                    p.playing = false;
                    auto hiss = [](int64_t i, float& l, float& r) { l = r = (i * 7919 >> 4 & 1) != 0 ? 1.0f / 32768.0f : 0.0f; };
                    p.run(640, {}, {choke});
                    const double left = p.run(44100 * 3, hiss).peak();
                    const double back = p.run(44100 * 2, music).peak();
                    check(left < 0.0005 && back > 0.002, "hiss starts no triggers" + name + ": " + std::to_string(left) + ", then " + std::to_string(back));
                }
                else if (what == 26)
                {
                    // A reset alone leaves nothing of what sounded either: an effect that is switched off and on again.
                    start(p, mode, source, false);
                    p.playing = order == 0;
                    p.p->reset(p.p);
                    const double left = p.run(44100 * 2, [](int64_t f, float& l, float& r) { l = r = f % 64 < 32 ? 0.0005f : -0.0005f; }).peak(); // new sound wakes it
                    check(left < 0.02, "a reset leaves nothing" + name + ": " + std::to_string(left));
                }
                else if (what == 14)
                {
                    // A live input that goes on is recorded and heard again, but not while FREEZE is on.
                    start(p, mode, music, order == 1);
                    p.playing = false;
                    const Audio a = p.run(44100 * 6, music, {choke});
                    check((a.peak(2000) > 0.002) == (order == 0), "a live input that goes on" + name + ": " + std::to_string(a.peak(2000)));
                }
                else
                {
                    // Waves that sound by themselves are silenced with the rest.
                    p.set("Source", 2.0);
                    p.set("Mode", mode);
                    p.set("Mix", 1.0);
                    p.activate();
                    const double before = p.run(44100 * 2, {}).peak();
                    p.playing = false;
                    const double left = p.run(44100 * 3, {}, {choke}).peak(320);
                    if (order == 1)
                        p.set("Bank", 3.0);
                    const double still = p.run(22050, {}).peak();
                    p.playing = true;
                    const double back = p.run(44100 * 2, {}).peak();
                    check(before > 0.002 && left < kDust && still < kDust && back > 0.002, "waves without notes" + name + ": " + std::to_string(before) + ", " + std::to_string(left)
                                                                                                 + ", " + std::to_string(still) + ", " + std::to_string(back));
                }
            }
}

void testNotes()
{
    Plugin p(SIXTEEN_INPUT_EXTERNAL);
    p.preset("wave-cloud");
    p.activate();
    auto ends = [&] {
        std::vector<int> ids;
        for (const Event& e : p.out)
            if (e.header.type == CLAP_EVENT_NOTE_END)
                ids.push_back(e.note.note_id);
        p.out.clear();
        return ids;
    };
    p.run(8000, {}, {note(0, CLAP_EVENT_NOTE_ON, 60, 10), note(10, CLAP_EVENT_NOTE_ON, 64, 11), note(20, CLAP_EVENT_NOTE_ON, 60, 12)});
    check(ends().empty(), "held notes go on");
    p.run(64, {}, {note(0, CLAP_EVENT_NOTE_OFF, 60, 10)});
    check(ends() == std::vector<int>{10}, "a note ends by its id");
    p.run(64, {}, {note(0, CLAP_EVENT_NOTE_OFF, -1, -1, 0.0, -1)});
    check(ends() == std::vector<int>({11, 12}), "a wildcard ends the rest");
    p.run(8000, {}, {note(0, CLAP_EVENT_NOTE_ON, 60, 20)});
    const Audio a = p.run(8000, {}, {note(64, CLAP_EVENT_NOTE_CHOKE, -1, -1, 0.0, -1)});
    check(ends() == std::vector<int>{20} && a.peak(0, 64) > 0.002 && a.peak(64 + 1200) < 0.002, "a choke silences it, " + std::to_string(a.peak(64 + 1200)));
    Timed m{0, {}};
    m.e.midi = {};
    m.e.midi.header = {sizeof m.e.midi, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
    m.e.midi.data[0] = 0x90;
    m.e.midi.data[1] = 67;
    m.e.midi.data[2] = 100;
    check(p.run(8000, {}, {m}).peak() > 0.01, "MIDI plays");
    m.e.midi.data[0] = 0xb0;
    m.e.midi.data[1] = 123;
    m.e.midi.data[2] = 0;
    p.run(64, {}, {m});
    check(ends().size() == 1, "all notes off");
}

void testScreen()
{
    Plugin p;
    p.activate();
    p.playing = true;
    p.screen->on_open(p.p, kW, kH);
    Picture kept, whole;
    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
    auto s = kept.surface();
    s.now_ms = 0; // first as a host without a clock
    check(p.screen->render(p.p, &s, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY) == 1 && dirty[0].width == kW && dirty[0].height == kH, "a full picture is one rectangle");
    const uint32_t again = p.screen->render(p.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
    check(again == 0, "nothing changed, nothing painted: " + std::to_string(again) + " at " + std::to_string(dirty[0].x) + ", " + std::to_string(dirty[0].y));
    check(p.screen->render(p.p, &s, true, dirty, 0) == 0, "no room for rectangles, nothing painted");
    p.screen->render(p.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);

    Rng rng{99};
    bool down = false, honest = true, equal = true;
    uint32_t clock = 1000;
    int wx = 0, wy = 0;
    for (int step = 0; step < 900; ++step)
    {
        for (int k = 0; k < 3; ++k)
        {
            const int x = rng.below(kW + 60) - 30, y = rng.below(kH + 60) - 30;
            const int what = rng.below(5);
            if (what < 2)
            {
                p.screen->touch(p.p, SIXTEEN_TOUCH_DOWN, x, y);
                down = true;
                if (what == 0)
                {
                    p.screen->touch(p.p, SIXTEEN_TOUCH_UP, x + rng.below(9) - 4, y);
                    down = false;
                }
            }
            else if (what == 2)
                p.screen->touch(p.p, SIXTEEN_TOUCH_MOVE, x, y);
            else if (what == 3)
            {
                p.screen->touch(p.p, SIXTEEN_TOUCH_UP, x, y);
                down = false;
            }
            else if (rng.below(4) == 0)
                p.screen->selector_turn(p.p, rng.below(3) - 1);
            else if (rng.below(8) == 0)
                p.screen->selector_push(p.p);
        }
        if (rng.below(40) == 0)
        {
            p.screen->on_close(p.p); // under the finger
            p.screen->on_open(p.p, kW, kH);
        }
        p.run(rng.below(2000) + 1, step % 90 < 60 ? Source(music) : Source());
        // Whatever changed was reported, whether the clock runs, stands still or is missing.
        clock += rng.below(3) == 0 ? 0u : static_cast<uint32_t>(rng.below(120));
        s.now_ms = step < 300 ? 0 : clock;
        Picture old = kept;
        const uint32_t n = p.screen->render(p.p, &s, false, dirty, 1 + static_cast<uint32_t>(rng.below(SIXTEEN_SCREEN_MAX_DIRTY)));
        for (int y = 0; y < kH && honest; ++y)
            for (int x = 0; x < kW && honest; ++x)
            {
                if (*kept.at(x, y) == *old.at(x, y))
                    continue;
                bool in = false;
                for (uint32_t i = 0; i < n; ++i)
                    in = in || (x >= dirty[i].x && x < dirty[i].x + dirty[i].width && y >= dirty[i].y && y < dirty[i].y + dirty[i].height);
                honest = in;
            }
        if (step % 6 == 0)
        {
            // The lamp of SEED goes out with the next picture; then a new picture of everything is the same.
            p.screen->render(p.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
            auto w = whole.surface();
            w.now_ms = s.now_ms;
            p.screen->render(p.p, &w, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
            if (equal && ! kept.same(whole, &wx, &wy))
                equal = false;
        }
    }
    check(honest, "every changed pixel is in a reported rectangle");
    check(equal, "painting parts gives the same picture as painting all, first difference at " + std::to_string(wx) + ", " + std::to_string(wy));
    check(kept.guardsIntact() && whole.guardsIntact(), "nothing is painted outside the surface");
    if (down)
        p.screen->touch(p.p, SIXTEEN_TOUCH_UP, 0, 0);
    p.run(4096, {});
    bool closed = ! p.gestureFault;
    for (const auto& g : p.open)
        closed = closed && g.second == 0;
    check(closed, "every gesture that began has ended");

    // Without a sound or a clock nothing moves that could hide it: every value, on every page and in every mode, repaints what shows it.
    Plugin still;
    still.activate();
    still.screen->on_open(still.p, kW, kH);
    still.run(44100, music);
    s.now_ms = 0;
    std::string stale;
    for (int page = 0; page < 7; ++page)
    {
        openPage(still, page);
        for (int mode = 0; mode < 6; ++mode)
            for (uint32_t i = 0; i < still.params->count(still.p); ++i)
            {
                clap_param_info_t info{};
                still.params->get_info(still.p, i, &info);
                for (const double at : {1.0, 0.55, 0.3}) // some neighbours in a list look the same
                {
                    const double v = info.min_value + at * (info.max_value - info.min_value);
                    still.set("Mode", mode);
                    still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                    still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                    still.set(info.name, info.flags & CLAP_PARAM_IS_STEPPED ? std::round(v) : v);
                    still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                    auto w = whole.surface();
                    still.screen->render(still.p, &w, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
                    if (stale.empty() && ! kept.same(whole, &wx, &wy))
                        stale = std::string(info.name) + " on page " + std::to_string(page) + " in mode " + std::to_string(mode) + " at " + std::to_string(wx) + ", " + std::to_string(wy);
                }
            }
    }
    check(stale.empty(), "each value repaints what shows it: " + stale);

    // LISTEN moves its level and its gain together, and only its own column is painted again.
    openPage(still, 4);
    tap(still, 740, 70);
    int painted = 0;
    for (int i = 0; i < 60; ++i)
    {
        still.run(4000, music);
        painted += static_cast<int>(still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY));
        still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
        auto w = whole.surface();
        still.screen->render(still.p, &w, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
        if (stale.empty() && ! kept.same(whole, &wx, &wy))
            stale = "step " + std::to_string(i) + " at " + std::to_string(wx) + ", " + std::to_string(wy);
    }
    check(painted > 60 && stale.empty(), "LISTEN repaints its level and its gain: " + stale);

    // With a clock, what glides takes its other panels along, and the page asks for each picture until everything has settled.
    openPage(still, 0);
    for (const auto& move : {std::pair<const char*, double>{"Time", 0.9}, {"Size", 0.2}, {"Freeze", 1.0}, {"Time", 0.1}, {"Freeze", 0.0}, {"Reverb", 0.9}, {"Mode", 5.0}, {"Mode", 3.0}})
    {
        still.set(move.first, move.second);
        still.run(64, {});
        int pictures = 0, asked = still.host.redraws;
        do
        {
            asked = still.host.redraws;
            clock += 33;
            s.now_ms = clock;
            still.screen->render(still.p, &s, false, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
            auto w = whole.surface();
            w.now_ms = clock;
            still.screen->render(still.p, &w, true, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
            if (stale.empty() && ! kept.same(whole, &wx, &wy))
                stale = std::string(move.first) + " after " + std::to_string(pictures) + " pictures at " + std::to_string(wx) + ", " + std::to_string(wy);
        } while (still.host.redraws != asked && ++pictures < 400);
        check(pictures < 400, std::string("the sky settles after a new ") + move.first);
        check(pictures > 2 || std::strcmp(move.first, "Time"), "and TIME glides over some pictures: " + std::to_string(pictures));
    }
    check(stale.empty(), "a gliding picture is painted in parts as it is as a whole: " + stale);

    // Each control does what it shows.
    Plugin q;
    q.activate();
    q.screen->on_open(q.p, kW, kH);
    check(q.host.suggested == 0, "the encoders follow the open page");
    for (int m = 0; m < 6; ++m)
    {
        tap(q, 130 * m + 65, 143);
        check(q.value("Mode") == m, "mode tab " + std::to_string(m));
    }
    openPage(q, 3);
    check(q.host.suggested == 3, "a tab turns the encoders' page");
    q.screen->touch(q.p, SIXTEEN_TOUCH_DOWN, 20, 96);
    check(q.value("Time") < 0.01 && q.value("Size") < 0.02, "the tape is a pad, bottom left");
    q.screen->touch(q.p, SIXTEEN_TOUCH_MOVE, 510, 6);
    q.screen->touch(q.p, SIXTEEN_TOUCH_UP, 510, 6);
    check(q.value("Time") > 0.99 && q.value("Size") > 0.98, "top right");
    q.screen->touch(q.p, SIXTEEN_TOUCH_DOWN, 271, 117);
    q.screen->touch(q.p, SIXTEEN_TOUCH_UP, 271, 117);
    check(std::fabs(q.value("Time") - 0.5) < 0.01 && q.value("Size") > 0.98, "the scale under it sets TIME alone");
    tap(q, 385, 102);
    check(std::fabs(q.value("Time") - 0.75) < 0.01 && q.value("Size") > 0.98, "and so does the last of the sky above it");
    q.set("Size", 0.0);
    q.run(64, {});
    sixteen_screen_rect_t some[SIXTEEN_SCREEN_MAX_DIRTY];
    Picture sky;
    auto surface = sky.surface();
    q.screen->render(q.p, &surface, false, some, SIXTEEN_SCREEN_MAX_DIRTY);
    q.screen->touch(q.p, SIXTEEN_TOUCH_DOWN, 385, 102);
    q.screen->touch(q.p, SIXTEEN_TOUCH_MOVE, 385, 40);
    q.screen->touch(q.p, SIXTEEN_TOUCH_UP, 385, 40);
    check(q.value("Size") > 0.5, "but the sun can be lifted from the ground");
    tap(q, 60, 180);
    check(q.value("Freeze") == 1.0, "FREEZE");
    openPage(q, 2);
    const double before = q.value("Feedback");
    q.screen->touch(q.p, SIXTEEN_TOUCH_DOWN, 40, 226);
    q.screen->touch(q.p, SIXTEEN_TOUCH_MOVE, 100, 226);
    q.screen->touch(q.p, SIXTEEN_TOUCH_MOVE, 120, 226);
    q.screen->touch(q.p, SIXTEEN_TOUCH_UP, 120, 226);
    check(q.value("Feedback") > before + 0.05, "a knob is dragged");

    // SEED starts a sound by hand.
    Plugin h;
    h.preset("hold-seed");
    h.set("Mix", 1.0);
    h.set("Reverb", 0.0);
    h.activate();
    h.screen->on_open(h.p, kW, kH);
    const Audio quiet = h.run(44100, music);
    h.screen->touch(h.p, SIXTEEN_TOUCH_DOWN, 190, 180);
    const Audio held = h.run(22050, music);
    h.screen->touch(h.p, SIXTEEN_TOUCH_UP, 190, 180);
    h.run(44100, music);
    const Audio after = h.run(22050, music);
    check(quiet.peak() < 1e-4 && held.peak() > 0.03 && after.peak() < 1e-3,
          "SEED: " + std::to_string(quiet.peak()) + ", " + std::to_string(held.peak()) + ", " + std::to_string(after.peak()));

    // Version 1 of the extension
    const auto* one = static_cast<const sixteen_plugin_screen_v1_t*>(q.p->get_extension(q.p, SIXTEEN_EXT_SCREEN_V1));
    check(one != nullptr, "version 1");
    if (one)
    {
        Picture v;
        sixteen_screen_surface_v1_t s1{};
        s1.pixels = v.at(0, 0);
        s1.width = kW;
        s1.height = kH;
        s1.stride = Picture::kStride;
        one->on_open(q.p);
        check(one->render(q.p, &s1, true) && ! one->render(q.p, &s1, false), "version 1 paints");
        uint32_t ids[SIXTEEN_SCREEN_V1_KNOB_COUNT];
        char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE];
        check(one->knobs(q.p, ids, tab) && ids[0] == q.id("Feedback"), "version 1 has the page's encoders");
    }
}

// Sound on one thread, everything a host does on its main thread on the other. A thread sanitizer sees more here.
void testThreads(const std::vector<PresetName>& list, int turns)
{
    Plugin p;
    p.activate();
    std::atomic<bool> stop{false};
    std::atomic<int> bad{0};
    std::thread audio([&] {
        Rng rng{5};
        while (! stop.load(std::memory_order_relaxed))
        {
            std::vector<Timed> events;
            if (rng.below(3) == 0)
                events.push_back(note(rng.below(1000), CLAP_EVENT_NOTE_ON, 40 + rng.below(40)));
            if (rng.below(3) == 0)
                events.push_back(note(rng.below(1000), CLAP_EVENT_NOTE_OFF, -1));
            if (rng.below(2) == 0)
                events.push_back(setParam(rng.below(1000), static_cast<clap_id>(1 + rng.below(39)), rng.below(100) * 0.01));
            const Audio a = p.run(1024, rng.below(4) ? Source(music) : Source(), events, {64, 17, 64, 5});
            for (size_t i = 0; i < a.l.size(); ++i)
                if (! std::isfinite(a.l[i]) || ! std::isfinite(a.r[i]) || std::fabs(a.l[i]) > 6.0f)
                    ++bad;
        }
        p.p->stop_processing(p.p);
        p.processing = false;
    });
    Rng rng{17};
    std::vector<std::vector<uint8_t>> kept;
    Picture picture;
    auto s = picture.surface();
    sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
    p.screen->on_open(p.p, kW, kH);
    bool loads = true;
    for (int i = 0; i < turns; ++i)
    {
        const int what = rng.below(40);
        if (what < 22)
        {
            const int x = rng.below(kW), y = rng.below(kH);
            p.screen->touch(p.p, SIXTEEN_TOUCH_DOWN, x, y);
            p.screen->touch(p.p, SIXTEEN_TOUCH_MOVE, x + rng.below(60) - 30, y + rng.below(60) - 30);
            p.screen->touch(p.p, SIXTEEN_TOUCH_UP, x, y);
        }
        else if (what < 34)
            p.screen->render(p.p, &s, rng.below(6) == 0, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
        else if (what < 35)
            p.screen->selector_push(p.p);
        else if (what < 36)
            loads = p.preset(list[static_cast<size_t>(rng.below(static_cast<int>(list.size())))].key.c_str()) && loads;
        else if (what < 37)
        {
            if (kept.size() < 4)
                kept.push_back(p.save());
            else
                kept[static_cast<size_t>(rng.below(4))] = p.save();
        }
        else if (what < 38 && ! kept.empty())
            loads = p.load(kept[static_cast<size_t>(rng.below(static_cast<int>(kept.size())))]) && loads;
        else
        {
            char text[64];
            double v = 0.0;
            const auto id = static_cast<clap_id>(1 + rng.below(39));
            p.params->get_value(p.p, id, &v);
            p.params->value_to_text(p.p, id, v, text, sizeof text);
            p.pages->count(p.p);
        }
        if (rng.below(4) == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(rng.below(400)));
    }
    p.screen->on_close(p.p);
    stop = true;
    audio.join();
    check(loads, "states and presets load while it plays");
    check(bad == 0, "the sound stays in bounds while the other thread works: " + std::to_string(bad) + " bad frames");
}

void shots(const std::string& folder)
{
    static const char* const kModeNames[] = {"grain", "delay", "swarm", "stretch", "loop", "spectral"};
    static const char* const kPageNames[] = {"play", "random", "space", "seed", "input", "mod", "route"};
    auto shot = [&](Plugin& p, const std::string& name, const Source& sound = music) {
        Picture pic;
        auto s = pic.surface();
        sixteen_screen_rect_t dirty[SIXTEEN_SCREEN_MAX_DIRTY];
        for (uint32_t k = 0; k < 60; ++k) // two seconds, so that the wind has come up
        {
            p.run(1470, sound);
            s.now_ms = 1000 + k * 100 / 3;
            p.screen->render(p.p, &s, k == 0, dirty, SIXTEEN_SCREEN_MAX_DIRTY);
        }
        writePng(folder + "/" + name + ".png", pic);
    };
    static const char* const kSound[] = {"first-light", "many-taps", "thick-air", "stretch", "loop", "glass"};
    for (int m = 0; m < 6; ++m)
    {
        Plugin p;
        p.preset(kSound[m]);
        p.activate();
        p.screen->on_open(p.p, kW, kH);
        p.run(44100 * 11 + m * 3000, music);
        shot(p, std::string("mode-") + kModeNames[m]);
    }
    Plugin p;
    p.activate();
    p.screen->on_open(p.p, kW, kH);
    p.run(44100 * 6, music);
    tap(p, 600, 180);
    p.set("Mode", 4);
    p.run(44100 * 3, music);
    tap(p, 649, 180);
    p.set("Mode", 0);
    p.set("Trigger", 1);
    p.set("Mod Shape", 7);
    p.set("Mod>Pitch", 1);
    p.set("Mod>Density", 0.4);
    p.set("Mod>Mix", -0.3);
    p.set("Pitch Rnd", 0.2);
    p.set("Time Rnd", -0.5);
    p.run(44100 * 3, music);
    for (int i = 0; i < 7; ++i)
    {
        openPage(p, i);
        p.run(3000, music);
        shot(p, std::string("page-") + kPageNames[i]);
    }
    openPage(p, 0);
    p.set("Freeze", 1);
    p.set("Reverb", 0.7);
    p.run(44100, {});
    tap(p, 550, 180); // STORE
    shot(p, "frozen", {});
    tap(p, 550, 180); // Clear
    shot(p, "clear", {});
    Plugin w(SIXTEEN_INPUT_EXTERNAL);
    w.preset("wave-cloud");
    w.activate();
    w.screen->on_open(w.p, kW, kH);
    openPage(w, 4);
    w.run(44100 * 2, {}, {note(0, CLAP_EVENT_NOTE_ON, 57), note(0, CLAP_EVENT_NOTE_ON, 64)});
    shot(w, "waves", {});
}

// A preset on a drum pattern and chords, or played by notes, for `play` frames and what rings on after them.
Audio playPreset(const PresetName& preset, int64_t play, int64_t all)
{
    Plugin p;
    const bool waves = preset.key.compare(0, 5, "wave-") == 0;
    if (waves)
        p.input->set_source(p.p, SIXTEEN_INPUT_EXTERNAL);
    p.preset(preset.key.c_str());
    p.activate();
    std::vector<Timed> notes;
    if (waves)
        for (int k = 0; k < 16; ++k)
        {
            static const int kKeys[8] = {57, 60, 64, 67, 53, 57, 60, 65};
            notes.push_back(note(k * 22050, CLAP_EVENT_NOTE_ON, kKeys[k % 8], k));
            notes.push_back(note(k * 22050 + 19000, CLAP_EVENT_NOTE_OFF, kKeys[k % 8], k));
        }
    if (preset.key == "hold-seed")
        for (int k = 0; k < 8; ++k)
        {
            notes.push_back(note(k * 44100 + 11025, CLAP_EVENT_NOTE_ON, k & 1 ? 67 : 60, k));
            notes.push_back(note(k * 44100 + 33075, CLAP_EVENT_NOTE_OFF, k & 1 ? 67 : 60, k));
        }
    while (! notes.empty() && notes.back().at >= all)
        notes.pop_back();
    return p.run(all, waves ? Source() : Source([&](int64_t f, float& l, float& r) { if (f < play) music(f, l, r); }), notes);
}

// The owner chose this sound by ear: it may not change by a single bit. The numbers come from the build they chose, and
// each platform has its own, since the mathematics of their libraries differ in the last bits.
struct Sound
{
    const char* key;
    uint64_t mac, linux64, unit;
};
constexpr Sound kSounds[] = {
#include "sounds.inc"
};

uint64_t soundOf(const PresetName& preset)
{
    const Audio a = playPreset(preset, 44100 * 5, 44100 * 7);
    uint64_t h = 14695981039346656037ull;
    for (const std::vector<float>* side : {&a.l, &a.r})
        for (const float x : *side)
        {
            uint32_t bits;
            const float v = x + 0.0f; // the same number for both zeros
            std::memcpy(&bits, &v, sizeof bits);
            h = (h ^ bits) * 1099511628211ull;
        }
    return h;
}

void testSounds(const std::vector<PresetName>& list)
{
    for (const PresetName& preset : list)
    {
        if (! mine())
            continue;
        const auto sound = std::find_if(std::begin(kSounds), std::end(kSounds), [&](const Sound& s) { return preset.key == s.key; });
        check(sound != std::end(kSounds), "no fingerprint for the sound of " + preset.key);
        if (sound == std::end(kSounds))
            continue;
#if defined(__APPLE__) && defined(__aarch64__)
        const uint64_t want = sound->mac;
#elif defined(__linux__) && defined(__aarch64__)
        const uint64_t want = sound->linux64;
#elif defined(__arm__)
        const uint64_t want = sound->unit;
#else
        const uint64_t want = 0; // not known: nothing to compare with
#endif
        const uint64_t is = soundOf(preset);
        char text[40];
        std::snprintf(text, sizeof text, "0x%016llx", static_cast<unsigned long long>(is));
        check(want == 0 || is == want, preset.key + " does not sound as it did: " + text);
    }
}

void renders(const std::string& folder, const std::vector<PresetName>& list)
{
    for (size_t i = 0; i < list.size(); ++i)
    {
        const int64_t play = 44100 * 8;
        const Audio a = playPreset(list[i], play, 44100 * 11);
        double sum = 0.0;
        for (size_t k = 0; k < static_cast<size_t>(play); ++k)
            sum += static_cast<double>(a.l[k]) * a.l[k] + static_cast<double>(a.r[k]) * a.r[k];
        char name[96];
        std::snprintf(name, sizeof name, "/%02zu %s.wav", i + 1, list[i].name.c_str());
        writeWav(folder + name, a);
        std::printf("%-28s peak %5.2f  rms %6.1f dB\n", list[i].name.c_str(), a.peak(), 10.0 * std::log10(sum / (2.0 * play) + 1e-12));
    }
    Audio dry;
    for (int64_t f = 0; f < 44100 * 8; ++f)
    {
        float l = 0.0f, r = 0.0f;
        music(f, l, r);
        dry.l.push_back(l);
        dry.r.push_back(r);
    }
    writeWav(folder + "/00 Without the effect.wav", dry);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    std::string path = argv[1];
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (! lib)
    {
        std::printf("%s\n", dlerror());
        return 1;
    }
    const auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry"));
    if (! entry || ! entry->init(path.c_str()))
        return 1;
    gFactory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    gPresets = static_cast<const clap_preset_discovery_factory_t*>(entry->get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
    if (! gFactory || ! gPresets || gFactory->get_plugin_count(gFactory) != 1)
        return 1;
    const clap_plugin_descriptor_t* d = gFactory->get_plugin_descriptor(gFactory, 0);
    gId = d->id;
    check(! std::strcmp(d->version, CIRRUS_VERSION), "the version");
    const std::vector<PresetName> list = presetList();
    const std::string what = argc > 3 ? argv[2] : "";
    if (what == "--shots")
        shots(argv[3]);
    else if (what == "--render")
        renders(argv[3], list);
    else if (what == "--sounds") // the fingerprints, for part 3 of 4: --sounds 3 4
    {
        choosePart(argv[3], argc > 4 ? argv[4] : "1");
        for (const PresetName& preset : list)
            if (mine())
                std::printf("SOUND %s 0x%016llx\n", preset.key.c_str(), static_cast<unsigned long long>(soundOf(preset)));
    }
    else if (what == "--threads")
        testThreads(list, std::atoi(argv[3]));
    else
    {
        if (what == "--part")
            choosePart(argv[3], argc > 4 ? argv[4] : "1");
        const std::function<void()> tests[] = {testDescription, testSource, testNotes, testHosts, testSleep, testSaves, testHostCalls, testScreen, testSilentHost,
                                               [&] { testThreads(list, 3000); }};
        for (const auto& test : tests)
            if (mine())
                test();
        // These take turns inside.
        testKeys();
        testStops();
        testShortest();
        testChokes();
        testTogether();
        testState();
        testPresetsAndSplits(list);
        testSounds(list);
    }
    entry->deinit();
    std::printf("%d checks, %d failed\n", gChecks.load(), gFailed.load());
    return gFailed ? 1 : 0;
}
