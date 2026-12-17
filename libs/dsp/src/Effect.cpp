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
    latL_.assign(LatencyFrames(), 0.0f);
    latR_.assign(LatencyFrames(), 0.0f);
    latPos_ = 0;
    Reset();
}

// In place: the signal from LatencyFrames() ago.
void Effect::DelayDry(float* left, float* right, std::uint32_t frames) noexcept {
    if (latL_.empty()) return;
    const auto n = static_cast<std::uint32_t>(latL_.size());
    for (std::uint32_t i = 0; i < frames; ++i) {
        std::swap(left[i], latL_[latPos_]);
        std::swap(right[i], latR_[latPos_]);
        if (++latPos_ == n) latPos_ = 0;
    }
}

void Effect::Process(float* left, float* right, std::uint32_t frames) noexcept {
    const bool bypass = Bypassed();
    if (bypass && wasBypassed_) {
        DelayDry(left, right, frames); // fully bypassed: untouched, but as late as when processing
        return;
    }
    processed_.fetch_add(1, std::memory_order_relaxed);
    frames = std::min<std::uint32_t>(frames, static_cast<std::uint32_t>(dryL_.size()));
    if (bypass == wasBypassed_ && latL_.empty()) {
        ProcessBlock(left, right, frames);
        return;
    }
    // The dry signal, delayed like the processed one (kept current even
    // while processing, so a bypass switch finds it ready).
    std::memcpy(dryL_.data(), left, frames * sizeof(float));
    std::memcpy(dryR_.data(), right, frames * sizeof(float));
    DelayDry(dryL_.data(), dryR_.data(), frames);
    ProcessBlock(left, right, frames);
    if (bypass == wasBypassed_) return;
    // Switching: crossfade between the dry and processed signal over this block.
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
