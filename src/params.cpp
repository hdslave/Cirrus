// SPDX-License-Identifier: MIT
#include "params.h"

#include "dsp/engine.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <strings.h>

namespace cirrus
{

namespace
{
const char* const kModeNames[] = {"Grain", "Delay", "Swarm", "Stretch", "Loop", "Spectral"};
const char* const kOffOn[] = {"Off", "On"};
const char* const kOverlapNames[] = {"Many", "One"};
const char* const kTriggerNames[] = {"Free", "Clock", "Hand"};
const char* const kClockNames[] = {"4 bars", "2 bars", "1 bar", "1/2", "1/2T", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
const char* const kCharacterNames[] = {"Clean", "12-bit", "Tape", "Worn tape"};
const char* const kBufferNames[] = {"Auto", "1 s", "2 s", "4 s", "8 s", "16 s"};
const char* const kChannelNames[] = {"Stereo", "Mono"};
const char* const kSourceNames[] = {"Input", "Auto", "Waves"};
const char* const kRightNames[] = {"Audio", "Trigger"};
const char* const kModNames[] = {"Off", "Sine", "Triangle", "Rise", "Fall", "Square", "Steps", "Smooth", "Follower"};
const char* const kSyncNames[] = {"Free", "8 bars", "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/4T", "1/8", "1/8T", "1/16"};
const char* const kBankNames[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"};

static_assert(std::size(kModeNames) == static_cast<size_t>(kModes) && std::size(kTriggerNames) == static_cast<size_t>(kTriggerSources), "names");
static_assert(std::size(kCharacterNames) == static_cast<size_t>(kCharacters) && std::size(kBufferNames) == static_cast<size_t>(kBufferLengths), "names");
static_assert(std::size(kSourceNames) == static_cast<size_t>(kSources) && std::size(kModNames) == static_cast<size_t>(kModShapes), "names");
static_assert(std::size(kBankNames) == static_cast<size_t>(kBanks), "names");

struct Names
{
    const char* const* at;
    int count;
};
template <size_t N> constexpr Names names(const char* const (&list)[N]) { return {list, static_cast<int>(N)}; }

Names namesOf(uint32_t p)
{
    switch (p)
    {
    case pMode: return names(kModeNames);
    case pFreeze:
    case pAutoGain:
    case pToTime:
    case pToSize:
    case pToPitch:
    case pToShape: return names(kOffOn);
    case pOverlap: return names(kOverlapNames);
    case pTrigger: return names(kTriggerNames);
    case pClock: return names(kClockNames);
    case pCharacter: return names(kCharacterNames);
    case pBuffer: return names(kBufferNames);
    case pChannels: return names(kChannelNames);
    case pSource: return names(kSourceNames);
    case pBank: return names(kBankNames);
    case pRightOut: return names(kRightNames);
    case pModShape: return names(kModNames);
    case pModSync: return names(kSyncNames);
    default: return {nullptr, 0};
    }
}

bool number(const char* text, double* out, const char** rest)
{
    char* end = nullptr;
    *out = std::strtod(text, &end);
    if (end == text || ! std::isfinite(*out))
        return false;
    while (*end == ' ')
        ++end;
    *rest = end;
    return true;
}

// Choices: text and back, one pair of functions for each parameter.
template <uint32_t P> void choiceTo(double v, char* out, uint32_t size)
{
    const Names n = namesOf(P);
    const int i = std::isfinite(v) ? static_cast<int>(std::lround(std::min(std::max(v, 0.0), n.count - 1.0))) : 0;
    std::snprintf(out, size, "%s", n.at[i]);
}
template <uint32_t P> bool choiceFrom(const char* text, double* out)
{
    const Names n = namesOf(P);
    while (*text == ' ')
        ++text;
    size_t length = std::strlen(text);
    while (length > 0 && text[length - 1] == ' ')
        --length;
    for (int i = 0; i < n.count; ++i)
        if (std::strlen(n.at[i]) == length && ! strncasecmp(n.at[i], text, length))
        {
            *out = i;
            return true;
        }
    return false;
}

void percentTo(double v, char* out, uint32_t size) { std::snprintf(out, size, "%.1f %%", v * 100.0); }
void signedPercentTo(double v, char* out, uint32_t size)
{
    std::snprintf(out, size, std::fabs(v) < 0.0005 ? "0.0 %%" : "%+.1f %%", v * 100.0);
}
bool percentFrom(const char* text, double* out)
{
    const char* rest;
    if (! number(text, out, &rest))
        return false;
    *out *= 0.01;
    return true;
}
void semitonesTo(double v, char* out, uint32_t size)
{
    const long n = std::lround(v);
    std::snprintf(out, size, n == 0 ? "0 st" : "%+ld st", n);
}
void centsTo(double v, char* out, uint32_t size)
{
    const long n = std::lround(v * 100.0);
    std::snprintf(out, size, n == 0 ? "0 ct" : "%+ld ct", n);
}
bool plainFrom(const char* text, double* out)
{
    const char* rest;
    return number(text, out, &rest);
}
void decibelsTo(double v, char* out, uint32_t size)
{
    std::snprintf(out, size, std::fabs(v) < 0.05 ? "0.0 dB" : "%+.1f dB", v);
}
void rateTo(double v, char* out, uint32_t size)
{
    const double f = modHertz(v);
    std::snprintf(out, size, f < 0.1 ? "%.3f Hz" : f < 10.0 ? "%.2f Hz" : "%.1f Hz", f);
}
bool rateFrom(const char* text, double* out)
{
    const char* rest;
    if (! number(text, out, &rest))
        return false;
    *out = *out <= 0.02 ? 0.0 : std::log(*out / 0.02) / std::log(1000.0);
    return true;
}

constexpr uint32_t kTurn = CLAP_PARAM_IS_AUTOMATABLE;
constexpr uint32_t kStep = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
constexpr uint32_t kList = kStep | CLAP_PARAM_IS_ENUM;

constexpr ParamInfo amount(Param p, const char* name, double def)
{
    return {idOf(p), name, 0.0, 1.0, def, kTurn, percentTo, percentFrom};
}
constexpr ParamInfo both(Param p, const char* name, double def)
{
    return {idOf(p), name, -1.0, 1.0, def, kTurn, signedPercentTo, percentFrom};
}
template <uint32_t P> constexpr ParamInfo list(const char* name, int count, double def)
{
    return {P + 1, name, 0.0, count - 1.0, def, kList, choiceTo<P>, choiceFrom<P>};
}
} // namespace

const float kClockBeats[] = {16.0f, 8.0f, 4.0f, 2.0f, 4.0f / 3.0f, 1.0f, 2.0f / 3.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f, 0.0625f};
const float kModBeats[] = {0.0f, 32.0f, 16.0f, 8.0f, 4.0f, 2.0f, 1.0f, 2.0f / 3.0f, 0.5f, 1.0f / 3.0f, 0.25f};
static_assert(std::size(kClockBeats) == std::size(kClockNames) && std::size(kModBeats) == std::size(kSyncNames), "names");

double modHertz(double value) { return 0.02 * std::pow(1000.0, value); }

const char* choiceText(uint32_t param, int choice)
{
    const Names n = namesOf(param);
    return n.at && choice >= 0 && choice < n.count ? n.at[choice] : nullptr;
}

const ParamInfo kParamTable[kParams] = {
    list<pMode>("Mode", kModes, kGrain),
    amount(pTime, "Time", 0.15),
    amount(pSize, "Size", 0.65),
    {idOf(pPitch), "Pitch", -24.0, 24.0, 0.0, kStep, semitonesTo, plainFrom},
    amount(pDensity, "Density", 0.72),
    amount(pShape, "Shape", 0.6),
    amount(pFeedback, "Feedback", 0.0),
    amount(pMix, "Mix", 0.5),
    amount(pReverb, "Reverb", 0.25),
    list<pFreeze>("Freeze", 2, 0),
    both(pTimeRnd, "Time Rnd", 0.0),
    both(pSizeRnd, "Size Rnd", 0.0),
    both(pShapeRnd, "Shape Rnd", 0.0),
    both(pPitchRnd, "Pitch Rnd", 0.0),
    amount(pSpread, "Spread", 0.5),
    list<pOverlap>("Overlap", 2, 0),
    list<pTrigger>("Trigger", kTriggerSources, kFree),
    list<pClock>("Clock", std::size(kClockNames), 7),
    list<pCharacter>("Character", kCharacters, kClean),
    list<pBuffer>("Buffer", kBufferLengths, kAutoLength),
    list<pChannels>("Channels", 2, 0),
    list<pAutoGain>("Auto Gain", 2, 0),
    {idOf(pGain), "Gain", -30.0, 30.0, 0.0, kTurn, decibelsTo, plainFrom},
    list<pSource>("Source", kSources, kAuto),
    list<pBank>("Bank", kBanks, 0),
    amount(pWave, "Wave", 0.0),
    list<pRightOut>("Right Out", 2, 0),
    list<pModShape>("Mod Shape", kModShapes, kModOff),
    {idOf(pModRate), "Mod Rate", 0.0, 1.0, 0.5, kTurn, rateTo, rateFrom},
    list<pModSync>("Mod Sync", std::size(kSyncNames), 0),
    list<pToTime>("Mod>Time", 2, 0),
    list<pToSize>("Mod>Size", 2, 0),
    list<pToPitch>("Mod>Pitch", 2, 0),
    list<pToShape>("Mod>Shape", 2, 0),
    both(pToDensity, "Mod>Density", 0.0),
    both(pToFeedback, "Mod>Feedback", 0.0),
    both(pToMix, "Mod>Mix", 0.0),
    both(pToReverb, "Mod>Reverb", 0.0),
    {idOf(pFine), "Fine", -1.0, 1.0, 0.0, kTurn, centsTo, [](const char* t, double* v) {
         if (! plainFrom(t, v))
             return false;
         *v *= 0.01;
         return true;
     }},
};

#define SIX(a, b, c, d, e, f) {idOf(a), idOf(b), idOf(c), idOf(d), idOf(e), idOf(f), CLAP_INVALID_ID, CLAP_INVALID_ID}
const RemotePage kPageTable[kPages] = {
    {"Play", SIX(pTime, pSize, pPitch, pDensity, pShape, pMix)},
    {"Random", SIX(pTimeRnd, pSizeRnd, pPitchRnd, pSpread, pShapeRnd, pFine)},
    {"Space", SIX(pFeedback, pReverb, pMix, pCharacter, pBuffer, pChannels)},
    {"Seed", SIX(pMode, pTrigger, pClock, pDensity, pOverlap, pFreeze)},
    {"Input", SIX(pSource, pBank, pWave, pAutoGain, pGain, pRightOut)},
    {"Mod", SIX(pModShape, pModRate, pModSync, pToTime, pToSize, pToPitch)},
    {"Route", SIX(pToShape, pToDensity, pToFeedback, pToMix, pToReverb, pModShape)},
};
#undef SIX

} // namespace cirrus
