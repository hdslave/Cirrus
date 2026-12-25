// SPDX-License-Identifier: MIT
//
// The bundled presets. They live inside the .clap, so the preset-discovery provider declares one location of kind
// PLUGIN (no path), lists each preset with a load key, and names the plug-in it belongs to. The host passes the load
// key back to clap.preset-load. Projects store the keys: keep them, even when a preset gets another name.
#include "cirrus.h"
#include "plugins.h"

#include "dsp/engine.h"

#include <cstring>
#include <initializer_list>
#include <iterator>
#include <new>

namespace cirrus
{

namespace
{
constexpr int kMostSet = 20;
struct Preset
{
    const char* key;
    const char* name;
    Cirrus::Set set[kMostSet]; // up to the first that repeats MODE
};

// MODE comes first in each; everything that is not named keeps its default.
const Preset kPresets[] = {
    // GRAIN
    {"first-light", "First Light", {{pMode, kGrain}}},
    {"slow-weather", "Slow Weather",
     {{pMode, kGrain}, {pTime, 0.4}, {pSize, 0.82}, {pDensity, 0.8}, {pShape, 0.72}, {pTimeRnd, 0.6}, {pPitchRnd, 0.04}, {pSpread, 0.9}, {pMix, 0.6}, {pReverb, 0.55}, {pFeedback, 0.25}, {pBuffer, kSeconds8}}},
    {"octave-dust", "Octave Dust",
     {{pMode, kGrain}, {pTime, 0.2}, {pSize, 0.6}, {pPitch, 12}, {pDensity, 0.83}, {pShape, 0.35}, {pTimeRnd, 0.7}, {pSpread, 1.0}, {pMix, 0.45}, {pReverb, 0.5}}},
    {"backwards", "Backwards",
     {{pMode, kGrain}, {pTime, 0.12}, {pSize, 0.06}, {pDensity, 0.36}, {pShape, 0.8}, {pMix, 0.65}, {pReverb, 0.3}, {pSpread, 0.4}}},
    {"clicks", "Clicks and Crumbs",
     {{pMode, kGrain}, {pTime, 0.3}, {pSize, 0.41}, {pDensity, 0.86}, {pShape, 0.08}, {pTimeRnd, 1.0}, {pPitchRnd, 0.35}, {pSpread, 1.0}, {pMix, 0.5}, {pReverb, 0.2}}},
    {"eighth-notes", "Cut in Eighths",
     {{pMode, kGrain}, {pTime, 0.0}, {pSize, 0.53}, {pDensity, 0.5}, {pShape, 0.3}, {pTrigger, kClock}, {pClock, 7}, {pTimeRnd, 0.35}, {pSpread, 0.6}, {pMix, 0.6}, {pReverb, 0.15}}},
    {"sixteenth-rain", "Sixteenth Rain",
     {{pMode, kGrain}, {pTime, 0.25}, {pSize, 0.55}, {pDensity, 0.75}, {pShape, 0.2}, {pTrigger, kClock}, {pClock, 9}, {pTimeRnd, 0.8}, {pPitch, 12}, {pSpread, 1.0}, {pMix, 0.45}, {pReverb, 0.45}}},
    {"hold-seed", "Hold SEED",
     {{pMode, kGrain}, {pTime, 0.02}, {pSize, 0.48}, {pDensity, 0.24}, {pShape, 0.3}, {pTrigger, kHand}, {pMix, 0.7}, {pReverb, 0.2}, {pSpread, 0.5}}},
    {"warm-cassette", "Warm Cassette",
     {{pMode, kGrain}, {pTime, 0.35}, {pSize, 0.8}, {pDensity, 0.72}, {pShape, 0.6}, {pCharacter, kWornTape}, {pFeedback, 0.45}, {pTimeRnd, 0.3}, {pSpread, 0.6}, {pMix, 0.55}, {pReverb, 0.35}}},
    // DELAY
    {"plain-echo", "Plain Echo",
     {{pMode, kDelay}, {pTime, 0.0}, {pDensity, 0.5}, {pTrigger, kClock}, {pClock, 7}, {pShape, 0.0}, {pFeedback, 0.45}, {pMix, 0.4}, {pReverb, 0.1}, {pSpread, 0.0}}},
    {"dotted", "Dotted Echo",
     {{pMode, kDelay}, {pTime, 0.134}, {pDensity, 0.5}, {pTrigger, kClock}, {pClock, 9}, {pShape, 0.0}, {pFeedback, 0.5}, {pMix, 0.4}, {pReverb, 0.2}, {pCharacter, kTape}}},
    {"rising-echo", "Rising Echo",
     {{pMode, kDelay}, {pTime, 0.0}, {pDensity, 0.5}, {pTrigger, kClock}, {pClock, 5}, {pPitch, 7}, {pShape, 0.0}, {pFeedback, 0.6}, {pMix, 0.45}, {pReverb, 0.4}}},
    {"many-taps", "Many Taps",
     {{pMode, kDelay}, {pTime, 0.0}, {pDensity, 0.62}, {pShape, 0.0}, {pFeedback, 0.55}, {pMix, 0.5}, {pReverb, 0.35}}},
    {"comb", "Ringing Comb",
     {{pMode, kDelay}, {pTime, 0.0}, {pDensity, 0.93}, {pShape, 0.0}, {pFeedback, 0.86}, {pMix, 0.14}, {pReverb, 0.2}}},
    {"beat-slicer", "Beat Slicer",
     {{pMode, kDelay}, {pTime, 0.0}, {pDensity, 0.5}, {pTrigger, kClock}, {pClock, 5}, {pShape, 0.15}, {pTimeRnd, 0.6}, {pFeedback, 0.0}, {pMix, 1.0}, {pReverb, 0.05}, {pFreeze, 0}}},
    // SWARM
    {"swarm", "Swarm",
     {{pMode, kSwarm}, {pTime, 0.2}, {pSize, 0.55}, {pDensity, 0.86}, {pShape, 0.7}, {pSpread, 0.8}, {pMix, 0.55}, {pReverb, 0.35}}},
    {"thick-air", "Thick Air",
     {{pMode, kSwarm}, {pTime, 0.35}, {pSize, 1.0}, {pDensity, 0.96}, {pShape, 0.95}, {pSpread, 1.0}, {pMix, 0.65}, {pReverb, 0.65}, {pFeedback, 0.4}}},
    {"low-swarm", "Low Swarm",
     {{pMode, kSwarm}, {pTime, 0.3}, {pSize, 0.8}, {pPitch, -12}, {pDensity, 0.9}, {pShape, 0.75}, {pSpread, 0.7}, {pMix, 0.5}, {pReverb, 0.4}}},
    // STRETCH
    {"stretch", "Stretch",
     {{pMode, kStretch}, {pTime, 0.1}, {pSize, 0.55}, {pDensity, 0.3}, {pShape, 0.5}, {pMix, 0.6}, {pReverb, 0.3}}},
    {"fifth-above", "Fifth Above",
     {{pMode, kStretch}, {pTime, 0.0}, {pSize, 0.45}, {pPitch, 7}, {pDensity, 0.0}, {pShape, 0.5}, {pMix, 0.4}, {pReverb, 0.2}}},
    {"crawl", "Crawl",
     {{pMode, kStretch}, {pTime, 0.5}, {pSize, 0.75}, {pDensity, 0.7}, {pShape, 0.42}, {pModShape, kModRampUp}, {pModSync, 3}, {pToTime, 1}, {pTimeRnd, -0.4}, {pMix, 0.7}, {pReverb, 0.4}}},
    // LOOP
    {"loop", "Catch a Loop",
     {{pMode, kLoop}, {pTime, 0.25}, {pSize, 0.6}, {pDensity, 0.0}, {pShape, 0.5}, {pFeedback, 0.35}, {pMix, 0.45}, {pReverb, 0.15}}},
    {"dark-loop", "Dark Repeats",
     {{pMode, kLoop}, {pTime, 0.12}, {pSize, 0.5}, {pDensity, 0.35}, {pShape, 0.3}, {pFeedback, 0.65}, {pCharacter, kTape}, {pMix, 0.45}, {pReverb, 0.3}}},
    // SPECTRAL
    {"glass", "Glass",
     {{pMode, kSpectral}, {pTime, 0.3}, {pSize, 0.5}, {pDensity, 0.55}, {pShape, 0.5}, {pMix, 0.7}, {pReverb, 0.45}}},
    {"melted", "Melted",
     {{pMode, kSpectral}, {pTime, 0.5}, {pSize, 0.35}, {pPitch, -5}, {pDensity, 0.95}, {pShape, 0.3}, {pMix, 0.8}, {pReverb, 0.55}, {pFeedback, 0.3}}},
    {"robots", "Bent Spectrum",
     {{pMode, kSpectral}, {pTime, 0.2}, {pSize, 0.85}, {pDensity, 0.3}, {pShape, 0.8}, {pMix, 0.75}, {pReverb, 0.2}}},
    // With the modulator, and without an input
    {"tremor", "Tremor",
     {{pMode, kGrain}, {pTime, 0.1}, {pSize, 0.7}, {pDensity, 0.7}, {pModShape, kModSmooth}, {pModRate, 0.62}, {pToPitch, 1}, {pPitchRnd, -0.03}, {pToDensity, 0.15}, {pMix, 0.55}, {pReverb, 0.4}, {pSpread, 0.8}}},
    {"wave-cloud", "Wave Cloud (notes)",
     {{pMode, kGrain}, {pSource, kWavesOnly}, {pTime, 0.35}, {pSize, 0.78}, {pDensity, 0.78}, {pShape, 0.65}, {pTimeRnd, 0.25}, {pPitchRnd, 0.02}, {pSpread, 1.0}, {pMix, 1.0}, {pReverb, 0.5}, {pBank, 1}}},
    {"wave-plucks", "Wave Plucks (notes)",
     {{pMode, kGrain}, {pSource, kAuto}, {pTrigger, kHand}, {pTime, 0.3}, {pSize, 0.66}, {pDensity, 0.0}, {pShape, 0.12}, {pTimeRnd, 0.3}, {pSpread, 0.5}, {pMix, 1.0}, {pReverb, 0.4}, {pBank, 4}}},
};

const clap_preset_discovery_provider_descriptor_t kProvider = {CLAP_VERSION_INIT, "com.hdslave.cirrus-presets", "Cirrus", "hdslave"};

struct Provider
{
    clap_preset_discovery_provider_t clap;
    const clap_preset_discovery_indexer_t* indexer;
};

bool providerInit(const clap_preset_discovery_provider_t* p)
{
    const auto* indexer = static_cast<Provider*>(p->provider_data)->indexer;
    const clap_preset_discovery_location_t location = {CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "Cirrus",
                                                       CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr};
    return indexer->declare_location(indexer, &location);
}

void providerDestroy(const clap_preset_discovery_provider_t* p) { delete static_cast<Provider*>(p->provider_data); }

bool providerMetadata(const clap_preset_discovery_provider_t*, uint32_t kind, const char* location,
                      const clap_preset_discovery_metadata_receiver_t* receiver)
{
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN || location != nullptr)
        return false;
    const clap_universal_plugin_id_t plugin = {"clap", kDescriptor.id};
    for (const Preset& preset : kPresets)
    {
        if (! receiver->begin_preset(receiver, preset.name, preset.key))
            break; // the host wants no more
        receiver->add_plugin_id(receiver, &plugin);
        receiver->set_flags(receiver, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
    }
    return true;
}

const void* providerExtension(const clap_preset_discovery_provider_t*, const char*) { return nullptr; }

uint32_t factoryCount(const clap_preset_discovery_factory_t*) { return 1; }

const clap_preset_discovery_provider_descriptor_t* factoryDescriptor(const clap_preset_discovery_factory_t*, uint32_t index)
{
    return index == 0 ? &kProvider : nullptr;
}

const clap_preset_discovery_provider_t* factoryCreate(const clap_preset_discovery_factory_t*,
                                                      const clap_preset_discovery_indexer_t* indexer, const char* id)
{
    if (! indexer || std::strcmp(id, kProvider.id) != 0)
        return nullptr;
    auto* p = new (std::nothrow) Provider{};
    if (! p)
        return nullptr;
    p->indexer = indexer;
    p->clap = {&kProvider, p, providerInit, providerDestroy, providerMetadata, providerExtension};
    return &p->clap;
}
} // namespace

const clap_preset_discovery_factory_t kPresetDiscoveryFactory = {factoryCount, factoryDescriptor, factoryCreate};

bool Cirrus::loadPreset(const char* key)
{
    for (const Preset& preset : kPresets)
    {
        if (std::strcmp(preset.key, key) != 0)
            continue;
        double values[kParams];
        for (uint32_t i = 0; i < kParams; ++i)
            values[i] = kParamTable[i].def;
        for (int i = 0; i < kMostSet; ++i)
            if (i == 0 || preset.set[i].param != pMode) // the unused places of the list are all MODE
                values[preset.set[i].param] = preset.set[i].value;
        setAllFromMain(values);
        wake();
        if (hostParams_)
            hostParams_->rescan(host_, CLAP_PARAM_RESCAN_VALUES);
        if (hostPresetLoad_)
            hostPresetLoad_->loaded(host_, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key);
        return true;
    }
    if (hostPresetLoad_)
        hostPresetLoad_->on_error(host_, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, key, 0, "no such preset");
    return false;
}

} // namespace cirrus
