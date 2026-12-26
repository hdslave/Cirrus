// SPDX-License-Identifier: MIT
//
// Recordings as they are kept in memories and saved with a project: packed without any loss. A host may write the whole
// state again after every turn of a knob, so what is small and already packed keeps that from holding anything up.
#pragma once

#include "dsp/engine.h"

namespace cirrus
{

struct Packed
{
    static constexpr int kCompanded = 16; // 0..15 are shifts
    uint8_t mode = kGrain, character = kClean, length = kAutoLength;
    bool stereo = true;
    uint8_t waves = 0;
    float sampleRate = 44100.0f;
    int frames = 0;
    uint8_t picture[48] = {}; // its loudness, for the panel
    std::vector<uint8_t> audio, textures;
    bool empty() const { return audio.empty() && textures.empty(); }
    bool sameSound(const Packed& o) const // whatever mode plays it
    {
        return character == o.character && length == o.length && stereo == o.stereo && waves == o.waves &&
               sampleRate == o.sampleRate && frames == o.frames && audio == o.audio && textures == o.textures;
    }
};

Packed pack(const Recording& from);
// False, with an empty recording, when the bytes are damaged. Any bytes are safe to give it.
bool unpack(const Packed& from, Recording& to);

} // namespace cirrus
