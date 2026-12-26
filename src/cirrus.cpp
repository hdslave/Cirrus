// SPDX-License-Identifier: MIT
#include "cirrus.h"

#include "plugins.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace cirrus
{

namespace
{
const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_STEREO,
                                 "granular", "hdslave:granular", nullptr};
} // namespace

const clap_plugin_descriptor_t kDescriptor = {
    CLAP_VERSION_INIT,
    "com.hdslave.cirrus",
    "Cirrus",
    "hdslave",
    "https://github.com/hdslave",
    "",
    "",
    CIRRUS_VERSION,
    "Records what passes through it and plays it back as grains, echoes, clouds, loops, stretched time or a frozen spectrum",
    kFeatures};

namespace
{
const PluginDef kDef = {&kDescriptor, kParamTable, kParams, kPageTable, kPages, true, 1};

Cirrus& self(const clap_plugin_t* p) { return *static_cast<Cirrus*>(PluginBase::from(p)); }
} // namespace

const clap_plugin_t* createPlugin(const clap_host_t* host)
{
    auto* p = new (std::nothrow) Cirrus(host);
    return p ? p->clapPlugin() : nullptr;
}

Cirrus::Cirrus(const clap_host_t* host) : PluginBase(host, kDef)
{
    static_assert(kParams <= kMaxParams, "raise kMaxParams in plugin_base.h");
    for (uint32_t i = 0; i < kParams; ++i)
        apply(i, value(i));
}

void Cirrus::apply(uint32_t index, double value)
{
    Controls& c = engine_.controls;
    const auto v = static_cast<float>(value);
    const int choice = static_cast<int>(value + 0.5);
    switch (index)
    {
    case pMode: c.mode = choice; break;
    case pTime: c.time = v; break;
    case pSize: c.size = v; break;
    case pPitch:
    case pFine: c.pitch = static_cast<float>(this->value(pPitch) + this->value(pFine)); break;
    case pDensity: c.density = v; break;
    case pShape: c.shape = v; break;
    case pFeedback: c.feedback = v; break;
    case pMix: c.mix = v; break;
    case pReverb: c.reverb = v; break;
    case pFreeze: c.freeze = choice != 0; break;
    case pTimeRnd: c.timeRnd = v; break;
    case pSizeRnd: c.sizeRnd = v; break;
    case pShapeRnd: c.shapeRnd = v; break;
    case pPitchRnd: c.pitchRnd = v; break;
    case pSpread: c.spread = v; break;
    case pOverlap: c.single = choice != 0; break;
    case pTrigger: c.trigger = choice; break;
    case pClock: c.division = kClockBeats[choice]; break;
    case pCharacter: c.character = choice; break;
    case pBuffer: c.length = choice; break;
    case pChannels: c.mono = choice != 0; break;
    case pAutoGain: c.autoGain = choice != 0; break;
    case pGain: c.gain = static_cast<float>(std::pow(10.0, value / 20.0)); break;
    case pSource: c.source = choice; break;
    case pBank: c.bank = choice; break;
    case pWave: c.wave = v; break;
    case pRightOut: c.triggerOut = choice != 0; break;
    case pModShape: c.modShape = choice; break;
    case pModRate: c.modRate = static_cast<float>(modHertz(value)); break;
    case pModSync: c.modBeats = kModBeats[choice]; break;
    case pToTime: c.toTime = choice != 0; break;
    case pToSize: c.toSize = choice != 0; break;
    case pToPitch: c.toPitch = choice != 0; break;
    case pToShape: c.toShape = choice != 0; break;
    case pToDensity: c.toDensity = v; break;
    case pToFeedback: c.toFeedback = v; break;
    case pToMix: c.toMix = v; break;
    case pToReverb: c.toReverb = v; break;
    default: break;
    }
}

// ---- Processing -------------------------------------------------------------------------------------------------

bool Cirrus::onActivate(double sampleRate)
{
    for (uint32_t i = 0; i < kParams; ++i)
        apply(i, value(i));
    engine_.route(route_.load(std::memory_order_relaxed));
    bool hushed = false;
    if (! ready_ || readyRate_ != sampleRate)
    {
        // A frozen recording moves to the new engine.
        if (ready_ && waiting_.empty() && value(pFreeze) > 0.5)
        {
            waiting_ = frozen();
            hushed = engine_.recallsHushed();
        }
        ready_ = engine_.init(sampleRate);
        readyRate_ = sampleRate;
    }
    else
        engine_.reset();
    if (! ready_)
        return false;
    if (! waiting_.empty())
    {
        play(std::move(waiting_), hushed);
        waiting_ = Packed();
    }
    heldCount_ = 0;
    seedSounding_ = false;
    quietBlocks_ = 0;
    standing_ = engine_.resting();
    return true;
}

void Cirrus::onReset()
{
    engine_.reset();
    heldCount_ = 0;
    seedSounding_ = false;
    standing_ = engine_.resting();
}

bool Cirrus::turnsKnob(const clap_event_header_t* e) const
{
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE)
        return false;
    const int i = indexOf(reinterpret_cast<const clap_event_param_value_t*>(e)->param_id);
    return i < 0 || (kParamTable[i].flags & CLAP_PARAM_IS_STEPPED) == 0;
}

void Cirrus::stir()
{
    if (standing_ && ! engine_.hushed())
        engine_.reset(); // the same start, however the host cut the silence before it
    standing_ = false;
}

clap_process_status Cirrus::onProcess(const clap_process_t* p)
{
    if (p->audio_outputs_count < 1 || ! p->audio_outputs[0].data32 || p->audio_outputs[0].channel_count < 1 ||
        ! p->audio_outputs[0].data32[0])
        return CLAP_PROCESS_ERROR;
    const uint32_t frames = p->frames_count;

    // An input that is missing is silent; one channel feeds both sides.
    alignas(16) static constexpr float kSilence[kBlock] = {};
    const float *inL = nullptr, *inR = nullptr;
    if (p->audio_inputs_count > 0 && p->audio_inputs[0].data32 && p->audio_inputs[0].channel_count > 0 && p->audio_inputs[0].data32[0])
    {
        inL = inR = p->audio_inputs[0].data32[0];
        if (p->audio_inputs[0].channel_count > 1 && p->audio_inputs[0].data32[1])
            inR = p->audio_inputs[0].data32[1];
    }
    alignas(16) float spare[kBlock];
    float* const outL = p->audio_outputs[0].data32[0];
    const bool stereo = p->audio_outputs[0].channel_count > 1 && p->audio_outputs[0].data32[1];
    float* const outR = stereo ? p->audio_outputs[0].data32[1] : nullptr;

    engine_.watched = screenOpen_.load(std::memory_order_relaxed);

    // Something from the main thread may have ended the rest: another source, a memory to play, or its page.
    if (standing_ && ! engine_.resting())
        standing_ = false;

    // What the panel's buttons asked for.
    const uint32_t seeds = seeds_.load(std::memory_order_acquire);
    if (seeds != seedsSeen_)
    {
        seedsSeen_ = seeds;
        stir();
        engine_.seed(false); // a tap that came and went since the last block still starts one
        engine_.seed(true);
        seedSounding_ = true;
    }
    if (seedSounding_ && ! seedHeld_.load(std::memory_order_acquire))
    {
        engine_.seed(false);
        seedSounding_ = false;
    }
    const uint32_t learns = learns_.load(std::memory_order_acquire);
    if (learns != learnsSeen_)
    {
        learnsSeen_ = learns;
        stir();
        engine_.learnGain();
    }

    double beat = 0.0, perFrame = 2.0 / sampleRate_;
    bool playing = false, moves = false;
    if (const clap_event_transport_t* t = p->transport)
    {
        moves = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
        if ((t->flags & CLAP_TRANSPORT_HAS_TEMPO) && t->tempo > 0.0)
            perFrame = t->tempo / (60.0 * sampleRate_);
        if (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE)
        {
            beat = static_cast<double>(t->song_pos_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR);
            playing = moves;
        }
    }
    if (standing_ && moves && engine_.hushed())
        stir();
    slices(
        p,
        [&](uint32_t from, uint32_t to) {
            while (from < to)
            {
                while (standing_ && from < to)
                {
                    if (inL && (std::fabs(inL[from]) > 1e-5f || std::fabs(inR[from]) > 1e-5f))
                        stir();
                    else
                    {
                        outL[from] = 0.0f;
                        if (outR)
                            outR[from] = 0.0f;
                        ++from;
                    }
                }
                if (from == to)
                    return;
                const uint32_t n = std::min(to - from, static_cast<uint32_t>(engine_.untilBlock()));
                engine_.song({beat + from * perFrame, perFrame, playing, moves});
                engine_.process(inL ? inL + from : kSilence, inL ? inR + from : kSilence, outL + from, outR ? outR + from : spare,
                                static_cast<int>(n));
                from += n;
                unseen_ = true;
                standing_ = engine_.untilBlock() == kBlock && engine_.resting();
            }
        },
        [&](const clap_event_header_t* e) {
            // A knob that turns while nothing sounds, an automated one in every block, needs no engine until something does.
            if (! turnsKnob(e))
                stir();
            event(e, p->out_events);
        });

    const Engine::View& v = engine_.view();
    const bool heard = v.output.load(std::memory_order_relaxed) != 0 || v.input.load(std::memory_order_relaxed) != 0;
    if (screenOpen_.load(std::memory_order_relaxed))
    {
        // The picture moves about thirty times a second, while there is something to see.
        sinceDrawn_ += frames;
        if (sinceDrawn_ >= static_cast<uint32_t>(sampleRate_) / 30)
        {
            sinceDrawn_ = 0;
            stillFor_ = heard ? 0 : std::min(stillFor_ + 1, 1000u);
            if (stillFor_ < 60)
                screenChanged();
        }
    }
    if (standing_ && unseen_) // the last picture, however long nothing has been heard
    {
        unseen_ = false;
        if (screenOpen_.load(std::memory_order_relaxed))
            screenChanged();
    }
    const bool waits = engine_.hushed(); // for the song, among others, which wakes no plug-in that sleeps
    if (standing_ && ! waits)
        return CLAP_PROCESS_SLEEP; // silent until something wakes it
    // A host may stop calling after some seconds of silence, but the tape may still hold sound that is to come back.
    quietBlocks_ = heard ? 0 : quietBlocks_ + 1;
    if (quietBlocks_ >= 1024)
    {
        quietBlocks_ = 0;
        if (waits || ! engine_.resting())
            wake();
    }
    return CLAP_PROCESS_CONTINUE;
}

void Cirrus::event(const clap_event_header_t* e, const clap_output_events_t* out)
{
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || paramEvent(e))
        return;
    switch (e->type)
    {
    case CLAP_EVENT_NOTE_ON:
    {
        const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
        if (n->key >= 0 && n->key < 128)
            noteOn(n->port_index, n->channel, n->key, n->note_id, n->velocity);
        break;
    }
    case CLAP_EVENT_NOTE_OFF:
    case CLAP_EVENT_NOTE_CHOKE:
    {
        const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
        noteOff(n->port_index, n->channel, n->key, n->note_id, e->type == CLAP_EVENT_NOTE_CHOKE, e->time, out);
        break;
    }
    case CLAP_EVENT_MIDI:
    {
        const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);
        const int kind = m->data[0] & 0xf0, channel = m->data[0] & 0x0f;
        if (kind == 0x90 && m->data[2] > 0)
            noteOn(m->port_index, channel, m->data[1] & 0x7f, -1, m->data[2] / 127.0);
        else if (kind == 0x80 || kind == 0x90)
            noteOff(m->port_index, channel, m->data[1] & 0x7f, -1, false, e->time, out);
        else if (kind == 0xb0 && (m->data[1] == 120 || m->data[1] == 123))
            noteOff(-1, -1, -1, -1, m->data[1] == 120, e->time, out);
        break;
    }
    default: break;
    }
}

void Cirrus::noteOn(int port, int channel, int key, int id, double velocity)
{
    if (heldCount_ == kMostHeld) // forget the oldest
    {
        std::memmove(held_, held_ + 1, sizeof(Held) * (kMostHeld - 1));
        --heldCount_;
    }
    held_[heldCount_++] = {id, static_cast<int16_t>(port), static_cast<int16_t>(channel), static_cast<int16_t>(key)};
    engine_.noteOn(key, static_cast<float>(std::min(std::max(velocity, 0.0), 1.0)));
}

void Cirrus::noteOff(int port, int channel, int key, int id, bool choke, uint32_t time, const clap_output_events_t* out)
{
    // -1 stands for any, in the event and in what is held.
    auto match = [](int a, int b) { return a < 0 || b < 0 || a == b; };
    int kept = 0;
    for (int i = 0; i < heldCount_; ++i)
    {
        const Held h = held_[i];
        if (! (match(port, h.port) && match(channel, h.channel) && match(key, h.key) && match(id, h.id)))
        {
            held_[kept++] = h;
            continue;
        }
        if (out && out->try_push)
        {
            clap_event_note_t end{};
            end.header = {sizeof end, time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_END, 0};
            end.note_id = h.id;
            end.port_index = h.port;
            end.channel = h.channel;
            end.key = h.key;
            out->try_push(out, &end.header);
        }
        // The key stays down while another note holds it.
        bool still = false;
        for (int k = i + 1; k < heldCount_ && ! still; ++k)
            still = held_[k].key == h.key && ! (match(port, held_[k].port) && match(channel, held_[k].channel) && match(id, held_[k].id));
        for (int k = 0; k < kept && ! still; ++k)
            still = held_[k].key == h.key;
        if (! still)
            engine_.noteOff(h.key);
    }
    const bool all = key < 0 && id < 0;
    heldCount_ = kept;
    if (all && kept == 0)
        engine_.notesOff();
    if (choke && kept == 0)
        engine_.silence();
}

// ---- The panel's buttons ----------------------------------------------------------------------------------------

void Cirrus::seedDown()
{
    seedHeld_.store(true, std::memory_order_release);
    seeds_.fetch_add(1, std::memory_order_release);
    wake();
}

void Cirrus::seedUp()
{
    seedHeld_.store(false, std::memory_order_release);
    wake();
}

void Cirrus::learnGain()
{
    editFromScreen(pAutoGain, 1.0, Gesture::Single);
    learns_.fetch_add(1, std::memory_order_release);
    wake();
}

void Cirrus::screenOpen(bool open)
{
    screenOpen_.store(open, std::memory_order_relaxed);
    screenRendered(); // a request made while the page was closed must not block the next one
    wake(); // the picture may be older than the rest
}

bool Cirrus::store(int i)
{
    if (! ready_)
        return false;
    Recording r;
    if (! engine_.capture(r) || r.empty())
        return false;
    slots_[i] = pack(r);
    markDirty();
    screenChanged();
    return true;
}

bool Cirrus::recall(int i)
{
    const Packed& slot = slots_[i];
    if (slot.empty())
        return false;
    if (! ready_)
        waiting_ = slot;
    else if (! play(Packed(slot)))
        return false;
    // The controls that say how the recording is played come with it, as the host records them: then it is frozen.
    const struct
    {
        Param p;
        int v;
    } set[] = {{pMode, slot.mode}, {pCharacter, slot.character}, {pBuffer, slot.length}, {pChannels, slot.stereo ? 0 : 1}, {pFreeze, 1}};
    for (const auto& s : set)
        if (static_cast<int>(value(s.p) + 0.5) != s.v)
            editFromScreen(s.p, s.v, Gesture::Single);
    markDirty();
    wake();
    screenChanged();
    return true;
}

void Cirrus::clearSlot(int i)
{
    slots_[i] = Packed();
    markDirty();
    screenChanged();
}

// Puts a recording on the tape and keeps it as what is frozen, so that the next save need not pack it again.
bool Cirrus::play(Packed&& p, bool hushed)
{
    Recording r;
    if (! unpack(p, r) || ! engine_.recall(r, hushed))
        return false;
    frozen_ = std::move(p);
    frozenRecalled_ = true;
    return true;
}

// What is frozen now, packed again only when it is another recording than the last time.
const Packed& Cirrus::frozen()
{
    // One that was loaded and has not been on the tape yet is newer than what is there.
    if (! waiting_.empty())
        return waiting_;
    const uint32_t at = engine_.recording();
    if (ready_ && (frozen_.empty() || at != frozenAt_) && ! (frozenRecalled_ && engine_.recalled(at)))
    {
        Recording r;
        frozen_ = engine_.capture(r) && ! r.empty() ? pack(r) : Packed();
        frozenAt_ = at;
        frozenRecalled_ = false;
    }
    bool known = false;
    const int mode = ready_ ? engine_.recordedMode(known) : 0;
    if (known && mode != kSpectral && frozen_.mode != kSpectral)
        frozen_.mode = static_cast<uint8_t>(mode);
    return frozen_;
}

// ---- The saved state --------------------------------------------------------------------------------------------
//
// After the parameters: how many recordings (1 byte), then for each its place (0 the frozen tape, 1 .. 4 a memory), the
// memory it is the same as (0 none), mode, character, buffer length, stereo, the key of the waves on it plus 1 or 0 for
// sound from the input (a byte each), sample rate (float), frames, bytes of packed samples and bytes of SPECTRAL's
// textures (4 bytes each), a picture of its loudness, the samples and the textures. All little-endian.
//
// A host saves all of this again within seconds of any change, a turn of a knob included, on the thread that draws its
// screen. So the recordings stay packed, and the frozen one is written once when it is one of the memories.

namespace
{
constexpr size_t kPicture = sizeof(Packed::picture), kRecordingHeader = 23 + kPicture;

template <class T> void putLittle(uint8_t*& p, T v)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof v);
    for (int i = 0; i < 4; ++i)
        *p++ = static_cast<uint8_t>(bits >> (8 * i));
}
template <class T> T getLittle(const uint8_t*& p)
{
    uint32_t bits = 0;
    for (int i = 0; i < 4; ++i)
        bits |= static_cast<uint32_t>(*p++) << (8 * i);
    T v;
    std::memcpy(&v, &bits, sizeof v);
    return v;
}
} // namespace

bool Cirrus::writeMore(const clap_ostream_t* stream)
{
    const bool withFrozen = value(pFreeze) > 0.5 && ! frozen().empty();
    const Packed& live = waiting_.empty() ? frozen_ : waiting_;
    int same = 0;
    uint8_t count = withFrozen ? 1 : 0;
    for (int i = 0; i < kSlots; ++i)
    {
        count = static_cast<uint8_t>(count + (slots_[i].empty() ? 0 : 1));
        if (withFrozen && same == 0 && ! slots_[i].empty() && live.sameSound(slots_[i]))
            same = 1 + i;
    }
    if (! writeAll(stream, &count, 1))
        return false;
    // The memories first: the frozen one may be the same as one of them.
    for (int i = 1; i <= kSlots + 1; ++i)
    {
        const int place = i <= kSlots ? i : 0;
        const Packed& r = place > 0 ? slots_[place - 1] : live;
        if (place > 0 ? r.empty() : ! withFrozen)
            continue;
        const bool again = place == 0 && same > 0;
        uint8_t header[kRecordingHeader];
        uint8_t* p = header;
        *p++ = static_cast<uint8_t>(place);
        *p++ = static_cast<uint8_t>(again ? same : 0);
        *p++ = r.mode;
        *p++ = r.character;
        *p++ = r.length;
        *p++ = r.stereo ? 1 : 0;
        *p++ = r.waves;
        putLittle(p, r.sampleRate);
        putLittle(p, static_cast<uint32_t>(r.frames));
        putLittle(p, static_cast<uint32_t>(again ? 0 : r.audio.size()));
        putLittle(p, static_cast<uint32_t>(again ? 0 : r.textures.size()));
        std::memcpy(p, r.picture, kPicture);
        if (! writeAll(stream, header, sizeof header))
            return false;
        if (! again && (! writeAll(stream, r.audio.data(), r.audio.size()) || ! writeAll(stream, r.textures.data(), r.textures.size())))
            return false;
    }
    return true;
}

bool Cirrus::readMore(const uint8_t* data, size_t size, const double*)
{
    for (Packed& r : read_)
        r = Packed();
    if (size == 0)
        return true;
    const uint8_t* p = data;
    const uint8_t* const end = data + size;
    int count = *p++;
    bool seen[1 + kSlots] = {};
    while (count-- > 0)
    {
        if (static_cast<size_t>(end - p) < kRecordingHeader)
            return false;
        const int place = *p++, same = *p++;
        Packed r;
        r.mode = *p++;
        r.character = *p++;
        r.length = *p++;
        r.stereo = *p++ != 0;
        r.waves = *p++;
        r.sampleRate = getLittle<float>(p);
        r.frames = getLittle<int32_t>(p);
        const auto bytes = getLittle<uint32_t>(p), textures = getLittle<uint32_t>(p);
        std::memcpy(r.picture, p, kPicture);
        p += kPicture;
        if (place > kSlots || seen[place] || r.waves > 128 || r.mode >= kModes || r.character >= kCharacters || r.length >= kBufferLengths ||
            ! (r.sampleRate >= 8000.0f && r.sampleRate <= 384000.0f) || r.frames < 0 ||
            r.frames > Engine::kLongest * (r.stereo ? 1.0 : 2.0) * r.sampleRate || bytes > static_cast<size_t>(end - p) ||
            textures > static_cast<size_t>(end - p) - bytes)
            return false;
        if (same > 0)
        {
            if (place != 0 || same > kSlots || ! seen[same] || bytes + textures > 0)
                return false;
            const uint8_t mode = r.mode; // it may be played by another one
            r = read_[same];
            r.mode = mode;
        }
        else if ((bytes == 0) != (r.frames == 0) || bytes + textures == 0 ||
                 (bytes && (bytes < 2 || *p > Packed::kCompanded)) ||
                 (textures && textures != Recording::kTextureBytes))
            return false;
        else
        {
            r.audio.assign(p, p + bytes);
            p += bytes;
            r.textures.assign(p, p + textures);
            p += textures;
        }
        seen[place] = true;
        read_[place] = std::move(r);
    }
    return p == end;
}

void Cirrus::applyMore()
{
    for (int i = 0; i < kSlots; ++i)
    {
        slots_[i] = std::move(read_[1 + i]);
        read_[1 + i] = Packed();
    }
    waiting_ = Packed();
    engine_.cancelRecall();
    if (value(pFreeze) > 0.5 && ! read_[0].empty())
    {
        if (active_)
            play(std::move(read_[0]));
        else
            waiting_ = std::move(read_[0]);
    }
    read_[0] = Packed();
    wake();
}

// ---- Presets and extensions -------------------------------------------------------------------------------------

namespace
{
const clap_plugin_note_ports_t notePorts = {
    [](const clap_plugin_t*, bool input) -> uint32_t { return input ? 1 : 0; },
    [](const clap_plugin_t*, uint32_t index, bool input, clap_note_port_info_t* info) {
        if (! input || index != 0 || ! info)
            return false;
        *info = {0, CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI, CLAP_NOTE_DIALECT_CLAP, "Notes"};
        return true;
    }};
} // namespace
const clap_plugin_note_ports_t Cirrus::kNotePorts = notePorts;
const clap_plugin_tail_t Cirrus::kTail = {[](const clap_plugin_t* p) -> uint32_t {
    const Cirrus& m = self(p);
    return m.ready_ ? m.engine_.tail() : 0;
}};
const clap_plugin_preset_load_t Cirrus::kPresetLoad = {
    [](const clap_plugin_t* p, uint32_t kind, const char* location, const char* key) {
        return kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && ! location && key && self(p).loadPreset(key);
    }};
// Set by the host while the plug-in is not active: an effect on a track, or an instrument with or without a live input.
const sixteen_plugin_audio_input_t Cirrus::kAudioInput = {
    sizeof(sixteen_plugin_audio_input_t), SIXTEEN_AUDIO_INPUT_VERSION, [](const clap_plugin_t* p, uint32_t source) {
        self(p).route_.store(source == SIXTEEN_INPUT_TRACK ? kRouteTrack : kRouteInstrument, std::memory_order_relaxed);
    }};

const void* Cirrus::onExtension(const char* id)
{
    if (! std::strcmp(id, CLAP_EXT_NOTE_PORTS))
        return &kNotePorts;
    if (! std::strcmp(id, CLAP_EXT_TAIL))
        return &kTail;
    if (! std::strcmp(id, CLAP_EXT_PRESET_LOAD) || ! std::strcmp(id, CLAP_EXT_PRESET_LOAD_COMPAT))
        return &kPresetLoad;
    if (! std::strcmp(id, SIXTEEN_EXT_AUDIO_INPUT))
        return &kAudioInput;
    if (! std::strcmp(id, SIXTEEN_EXT_SCREEN))
        return &CirrusScreen::kVersion2;
    if (! std::strcmp(id, SIXTEEN_EXT_SCREEN_V1))
        return &CirrusScreen::kVersion1;
    return nullptr;
}

} // namespace cirrus
