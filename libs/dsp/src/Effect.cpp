#include "rgsdaw/dsp/Effect.h"

#include "rgsdaw/dsp/Compressor.h"
#include "rgsdaw/dsp/Delay.h"
#include "rgsdaw/dsp/Dynamics.h"
#include "rgsdaw/dsp/Eq.h"
#include "rgsdaw/dsp/Reverb.h"

#include <algorithm>
#include <cstring>

namespace rgsdaw::dsp {

void ParamSet::InitParams() noexcept {
    const auto ps = Params();
    for (std::size_t i = 0; i < ps.size() && i < kMaxEffectParams; ++i) params_[i].store(ps[i].def);
}

void ParamSet::SetParam(std::size_t index, float value) noexcept {
    const auto ps = Params();
    if (index >= ps.size()) return;
    params_[index].store(std::clamp(value, ps[index].min, ps[index].max), std::memory_order_relaxed);
}

float ParamSet::GetParam(std::size_t index) const noexcept {
    return index < kMaxEffectParams ? params_[index].load(std::memory_order_relaxed) : 0.0f;
}

int ParamSet::FindParam(std::string_view id) const noexcept {
    const auto ps = Params();
    for (std::size_t i = 0; i < ps.size(); ++i) {
        if (id == ps[i].id) return static_cast<int>(i);
    }
    return -1;
}

void Effect::Prepare(double sampleRate, std::uint32_t maxFrames) {
    sampleRate_ = sampleRate;
    dryL_.assign(maxFrames, 0.0f);
    dryR_.assign(maxFrames, 0.0f);
    OnPrepare(sampleRate, maxFrames);
    Reset();
}

void Effect::Process(float* left, float* right, std::uint32_t frames) noexcept {
    const bool bypass = Bypassed();
    if (bypass && wasBypassed_) return; // fully bypassed: untouched
    processed_.fetch_add(1, std::memory_order_relaxed);
    if (bypass == wasBypassed_) {
        ProcessBlock(left, right, frames);
        return;
    }
    // Switching: crossfade between the dry and processed signal over this block.
    frames = std::min<std::uint32_t>(frames, static_cast<std::uint32_t>(dryL_.size()));
    std::memcpy(dryL_.data(), left, frames * sizeof(float));
    std::memcpy(dryR_.data(), right, frames * sizeof(float));
    ProcessBlock(left, right, frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float t = (static_cast<float>(i) + 1.0f) / static_cast<float>(frames); // 0 -> 1
        const float wet = bypass ? 1.0f - t : t;
        left[i] = left[i] * wet + dryL_[i] * (1.0f - wet);
        right[i] = right[i] * wet + dryR_[i] * (1.0f - wet);
    }
    wasBypassed_ = bypass;
}

std::span<const EffectType> EffectTypes() noexcept {
    // Mixing order, roughly: clean up, shape, glue, space, catch the peaks.
    static constexpr EffectType kTypes[] = {{"eq", "EQ"},         {"gate", "Gate"},     {"compressor", "Compressor"},
                                            {"delay", "Delay"},   {"reverb", "Reverb"}, {"limiter", "Limiter"}};
    return kTypes;
}

std::unique_ptr<Effect> CreateEffect(std::string_view typeId) {
    if (typeId == "eq") return std::make_unique<Eq>();
    if (typeId == "compressor") return std::make_unique<Compressor>();
    if (typeId == "gate") return std::make_unique<Gate>();
    if (typeId == "delay") return std::make_unique<Delay>();
    if (typeId == "reverb") return std::make_unique<Reverb>();
    if (typeId == "limiter") return std::make_unique<Limiter>();
    return nullptr;
}

} // namespace rgsdaw::dsp
