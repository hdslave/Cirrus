// SPDX-License-Identifier: MIT
#include "source.h"

namespace cirrus
{

// ---------------------------------------------------------------- wave voice

void WaveVoice::init(float sampleRate)
{
    sampleRate_ = sampleRate;
    attack_ = kBlock / (0.004f * sampleRate);
    release_ = kBlock / (0.25f * sampleRate);
    slew_ = 1.0f - std::exp(-static_cast<float>(kBlock) * 0.025f * 48000.0f / sampleRate);
    fadeStep_ = kBlock / (0.0125f * sampleRate);
    reset();
}

void WaveVoice::reset()
{
    level_ = place_ = 0.0f;
    fade_ = 1.0f;
    bank_ = 0;
    fresh_ = true;
    walk_.init(1.01f / sampleRate_);
    reader_ = WaveReader();
}

void WaveVoice::render(int bank, int crush, bool frozen, const Spread& wave, float semitones, bool gate, Random& random,
                       float* out)
{
    const float from = level_ * fade_;
    level_ = clamp01(gate ? level_ + attack_ : level_ * (1.0f - release_) - 0.0005f);
    if (from <= 0.0f && level_ <= 0.0f)
    {
        fresh_ = true;
        std::memset(out, 0, sizeof(float) * kBlock);
        return;
    }
    if (fresh_)
        bank_ = bank;
    fade_ = clamp01(bank_ == bank ? fade_ + fadeStep_ : fade_ - fadeStep_);
    if (bank_ != bank && fade_ <= 0.0f)
        bank_ = bank;

    const float target = wave.walk(random, walk_, frozen ? 0 : kBlock, 1.0f, true);
    place_ = fresh_ ? target : place_ + (target - place_) * slew_;
    const float frequency =
        std::min(semitonesToRatio(clampf(semitones, -60.0f, 60.0f)) * kWaveRoot / sampleRate_, 0.25f);
    reader_.place(bank_, place_);
    if (fresh_)
        reader_.start(reader_.phase, frequency);
    fresh_ = false;
    reader_.render(out, kBlock, frequency);
    if (crush < 16)
        crushWave(out, kBlock, crush);
    const float to = level_ * fade_;
    F4 g = ramp4(from + (to - from) * (1.0f / kBlock), (to - from) * (1.0f / kBlock));
    const F4 dg = splat((to - from) * (4.0f / kBlock)), one = splat(1.0f), low = splat(-1.0f);
    for (int k = 0; k < kBlock; k += 4)
    {
        store(out + k, vmax(vmin(load(out + k), one), low) * g);
        g = g + dg;
    }
}

// ---------------------------------------------------------------- input gain

void GainControl::init(float sampleRate)
{
    block_ = kBlock / sampleRate;
    learn();
}

void GainControl::learn()
{
    time_ = 0.0f;
    peak_ = 0.0f;
    learned_ = gain_;
}

float GainControl::process(float peak)
{
    // Silence teaches nothing: the clock only runs while there is sound.
    if (peak > 0.001f || (time_ > 0.0f && time_ < kIgnore))
        time_ = std::min(time_ + block_, 100.0f);
    peak_ += (peak - peak_) * std::min((peak > peak_ ? 100.0f : 2.0f) * block_, 1.0f);
    if (time_ < kIgnore || peak < 0.001f)
        return gain_;
    const float wanted = std::min(0.9f / std::max(std::min(peak_, 0.9f), 0.001f), 40.0f);
    float speed;
    if (time_ < kLearnUntil)
        speed = wanted < gain_ ? 10.0f : 2.0f;
    else
        speed = wanted < gain_ ? 5.0f : (wanted > learned_ ? 0.01f : 0.5f);
    gain_ += (wanted - gain_) * std::min(speed * block_, 1.0f);
    if (time_ < kLearnUntil)
        learned_ = gain_;
    return gain_;
}

// ---------------------------------------------------------------- modulator

void Modulator::init(float sampleRate)
{
    fall_ = 1.0f - std::exp(-kBlock / (0.15f * sampleRate));
    reset();
}

void Modulator::reset()
{
    phase_ = held_ = before_ = after_ = level_ = 0.0f;
    cycle_ = 0;
}

float Modulator::next(ModShape shape, float cycles, bool locked, float songPhase, uint32_t songCycle, float inputPeak,
                      Random& random)
{
    level_ += (inputPeak - level_) * (inputPeak > level_ ? 0.35f : fall_);
    if (shape == kModOff)
        return 0.0f;
    if (shape == kModFollow)
        return clamp01(level_ * 1.25f);
    bool turned = false;
    if (locked)
    {
        turned = songCycle != cycle_;
        phase_ = songPhase;
    }
    else
    {
        phase_ += cycles;
        if (phase_ >= 1.0f)
        {
            phase_ -= static_cast<float>(static_cast<int>(phase_));
            turned = true;
        }
    }
    cycle_ = locked ? songCycle : cycle_ + turned;
    if (turned)
    {
        before_ = after_;
        held_ = after_ = random.centred();
    }
    const float p = phase_;
    const float triangle = p < 0.25f ? 4.0f * p : (p < 0.75f ? 2.0f - 4.0f * p : 4.0f * p - 4.0f);
    switch (shape)
    {
    case kModSine: return triangle * (1.5f - 0.5f * triangle * triangle) * 1.0f;
    case kModTriangle: return triangle;
    case kModRampUp: return 2.0f * p - 1.0f;
    case kModRampDown: return 1.0f - 2.0f * p;
    case kModSquare: return p < 0.5f ? 1.0f : -1.0f;
    case kModStep: return held_;
    case kModSmooth: return before_ + (after_ - before_) * smoothStep(p);
    default: return 0.0f;
    }
}

} // namespace cirrus
