// SPDX-License-Identifier: MIT
//
// The parameters. Projects store a parameter's id, which is its place in this list plus one: add new ones at the end,
// and add new choices to the end of a list of choices.
#pragma once

#include "plugin_base.h"

#include <cstdint>

namespace cirrus
{

enum Param : uint32_t
{
    pMode,
    pTime,
    pSize,
    pPitch,
    pDensity,
    pShape,
    pFeedback,
    pMix,
    pReverb,
    pFreeze,
    pTimeRnd,
    pSizeRnd,
    pShapeRnd,
    pPitchRnd,
    pSpread,
    pOverlap,
    pTrigger,
    pClock,
    pCharacter,
    pBuffer,
    pChannels,
    pAutoGain,
    pGain,
    pSource,
    pBank,
    pWave,
    pRightOut,
    pModShape,
    pModRate,
    pModSync,
    pToTime,
    pToSize,
    pToPitch,
    pToShape,
    pToDensity,
    pToFeedback,
    pToMix,
    pToReverb,
    pFine,
    kParams
};
constexpr clap_id idOf(Param p) { return p + 1; }

extern const ParamInfo kParamTable[kParams];

// The text of a choice, or null when the parameter is not a list of choices.
const char* choiceText(uint32_t param, int choice);

double modHertz(double value); // MOD RATE 0 .. 1
extern const float kClockBeats[], kModBeats[];

// The encoder pages, and which of them each tab of the panel opens.
enum Page
{
    kPagePlay,
    kPageRandom,
    kPageSpace,
    kPageSeed,
    kPageInput,
    kPageMod,
    kPageRoute,
    kPages
};
extern const RemotePage kPageTable[kPages];

} // namespace cirrus
