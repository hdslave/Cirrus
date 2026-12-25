// SPDX-License-Identifier: MIT
#include "triggers.h"

namespace cirrus
{

namespace
{
// Every bit that some seed of the block has, and in `all` those that every one has.
inline uint8_t bitsOf(const uint8_t* seeds, uint8_t& all)
{
    uint32_t words[kBlock / 4], every = 0xffffffffu, any = 0;
    std::memcpy(words, seeds, sizeof words);
    for (uint32_t w : words)
    {
        every &= w;
        any |= w;
    }
    every &= every >> 16;
    any |= any >> 16;
    all = static_cast<uint8_t>(every & (every >> 8));
    return static_cast<uint8_t>(any | (any >> 8));
}
} // namespace

void TriggerGenerator::init(float sampleRate)
{
    phase_ = 0.0f;
    ratio_ = 1.0f;
    maxFrequency_ = 130.81278f / sampleRate;
    defaultReset_ = resetAfter_ = static_cast<int>(sampleRate * 4.0f);
    sinceTick_ = defaultReset_;
    ticks_ = 0;
    divider_.init(8, 0.075f);
}

void TriggerGenerator::render(TriggerSource source, const uint8_t* seeds, float density, float linearFm, float expoFm,
                              Random& random, Triggers& out)
{
    out.count = 0;
    if (source == kClock)
    {
        clocked(seeds, clamp01(density + linearFm + expoFm), random, out);
        return;
    }
    density = clamp01(density + linearFm);
    const float fm = expoFm == 0.0f ? 1.0f : semitonesToRatio(expoFm * 60.0f);
    if (density < 0.48f)
        train(seeds, maxFrequency_ * semitonesToRatio(-density * 192.0f) * fm, false, random, out);
    else if (density > 0.52f)
        train(seeds, 0.5f * maxFrequency_ * semitonesToRatio(-(1.0f - density) * 192.0f) * fm, true, random, out);
    else // left to run by itself, the middle of the range is silent
        taps(seeds, density, out);
}

void TriggerGenerator::train(const uint8_t* seeds, float frequency, bool randomize, Random& random, Triggers& out)
{
    if (! randomize)
        ratio_ = 1.0f;
    float f = clampf(frequency * ratio_, 0.000001f, 0.25f);

    uint8_t all;
    const uint8_t any = bitsOf(seeds, all);
    const float after = phase_ + f * kBlock;
    if ((all & kSeedHeld) && ! (any & kSeedStart) && after < 0.999f)
    {
        phase_ = after; // held all through, and nothing falls into this block
        return;
    }

    for (int k = 0; k < kBlock; ++k)
    {
        const bool held = (seeds[k] & kSeedHeld) != 0;
        if (held)
            phase_ += f;
        float fraction = 0.0f;
        bool fire = false;
        if (seeds[k] & kSeedStart)
        {
            phase_ = 0.0f;
            fire = true;
        }
        else if (phase_ >= 1.0f)
        {
            phase_ -= 1.0f;
            fraction = phase_ / f;
            fire = true;
        }
        if (! fire)
            continue;
        if (randomize)
        {
            const float x = 0.1f + 0.9f * random.unit();
            ratio_ = 1.0f / (x * (1.0f + x * (0.5f + x * (0.3333f + x * 0.25f))));
            f = clampf(frequency * ratio_, 0.000001f, 0.25f);
        }
        if (held)
            out.add(k, fraction, randomize ? 0.0f : 1.0f);
    }
}

void TriggerGenerator::clocked(const uint8_t* seeds, float density, Random& random, Triggers& out)
{
    static constexpr int kDivisions[8] = {1, 2, 3, 4, 6, 8, 12, 16};
    const int division = density < 0.48f ? kDivisions[divider_.process(density * 2.15f)] : 1;
    const float root = density < 0.48f ? 1.01f : std::max((density - 0.52f) * 2.15f, 0.0f);
    const float probability = root * root;
    uint8_t all;
    if (! (bitsOf(seeds, all) & (kSeedNow | kSeedStart)))
    {
        sinceTick_ = std::min(sinceTick_ + kBlock, 1 << 28);
        return;
    }
    for (int k = 0; k < kBlock; ++k, ++sinceTick_)
    {
        const bool byHand = (seeds[k] & kSeedNow) != 0; // neither counted nor left to chance
        if (byHand)
            out.add(k, 0.0f, 1.0f);
        if (! (seeds[k] & kSeedStart))
            continue;
        // After a long pause the count starts again with the first tick.
        if (sinceTick_ >= resetAfter_)
            ticks_ = 0;
        resetAfter_ = std::max(defaultReset_, 4 * std::min(sinceTick_, 1 << 28));
        if (random.unit() < probability && ticks_ % division == 0 && ! byHand)
            out.add(k, 0.0f, probability >= 1.0f ? 1.0f : 0.0f);
        ticks_ = ticks_ == 47 ? 0 : ticks_ + 1;
        sinceTick_ = 0;
    }
    sinceTick_ = std::min(sinceTick_, 1 << 28);
}

void TriggerGenerator::taps(const uint8_t* seeds, float density, Triggers& out)
{
    for (int k = 0; k < kBlock; ++k)
        if (seeds[k] & kSeedStart)
            out.add(k, 0.0f, 1.0f - (density - 0.48f) * 25.0f);
}

} // namespace cirrus
