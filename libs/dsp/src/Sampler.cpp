#include "rgsdaw/dsp/Sampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rgsdaw::dsp {

namespace {

const ParamInfo kParams[] = {
    {"gain", "Gain", -24.0f, 12.0f, 0.0f, ParamUnit::Db},
    {"pitch", "Pitch", -24.0f, 24.0f, 0.0f, ParamUnit::Semitones},
    {"root", "Root", 0.0f, 127.0f, 60.0f, ParamUnit::Note},
    {"start", "Start", 0.0f, 99.0f, 0.0f, ParamUnit::Percent},
    {"oneshot", "One-shot", 0.0f, 1.0f, 1.0f, ParamUnit::Toggle},
    {"reverse", "Reverse", 0.0f, 1.0f, 0.0f, ParamUnit::Toggle},
    {"attack", "Attack", 0.1f, 5000.0f, 1.0f, ParamUnit::Ms, true},
    {"decay", "Decay", 1.0f, 5000.0f, 300.0f, ParamUnit::Ms, true},
    {"sustain", "Sustain", 0.0f, 100.0f, 100.0f, ParamUnit::Percent},
    {"release", "Release", 1.0f, 5000.0f, 60.0f, ParamUnit::Ms, true},
    {"velocity", "Velocity", 0.0f, 100.0f, 100.0f, ParamUnit::Percent}, // how much velocity sets the level
};

constexpr double kCutSeconds = 0.005;

// 4-point Hermite: smoother than linear when pitched, no ringing.
inline float Hermite(const float* d, std::size_t n, double pos) {
    const auto i = static_cast<std::ptrdiff_t>(pos);
    const auto t = static_cast<float>(pos - static_cast<double>(i));
    auto at = [&](std::ptrdiff_t k) {
        k = std::clamp<std::ptrdiff_t>(k, 0, static_cast<std::ptrdiff_t>(n) - 1);
        return d[k];
    };
    const float xm1 = at(i - 1), x0 = at(i), x1 = at(i + 1), x2 = at(i + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

} // namespace

Sampler::Sampler(std::shared_ptr<const audio::Clip> sample, double sampleFileRate)
    : sample_(std::move(sample)), fileRate_(sampleFileRate > 0.0 ? sampleFileRate : 48000.0) {
    InitParams();
}

std::span<const ParamInfo> Sampler::Params() const noexcept { return kParams; }

void Sampler::Prepare(double outputRate) {
    outRate_ = outputRate > 0.0 ? outputRate : 48000.0;
    for (Voice& v : voices_) v.stage = Stage::Off;
}

void Sampler::Audition(int key, float velocity) noexcept {
    auditionVelocity_.store(velocity, std::memory_order_relaxed);
    auditionKey_.store(key < 0 ? -1 : key, std::memory_order_release);
}

void Sampler::NoteOn(int key, float velocity, bool forceOneShot) noexcept {
    if (!sample_ || sample_->Frames() < 2) return;
    // A new hit on the same key cuts the one still ringing.
    for (Voice& v : voices_) {
        if (v.stage != Stage::Off && v.key == key) v.stage = Stage::Cut;
    }
    Voice* voice = nullptr;
    for (Voice& v : voices_) {
        if (v.stage == Stage::Off) {
            voice = &v;
            break;
        }
    }
    if (voice == nullptr) { // all busy: take the oldest
        voice = &voices_[0];
        for (Voice& v : voices_) {
            if (v.age < voice->age) voice = &v;
        }
    }
    const double frames = static_cast<double>(sample_->Frames() - 1);
    const double start = ParamD(kStart) / 100.0;
    voice->reverse = GetParam(kReverse) >= 0.5f;
    voice->oneShot = forceOneShot || GetParam(kOneShot) >= 0.5f;
    voice->key = key;
    voice->pos = voice->reverse ? (1.0 - start) * frames : start * frames;
    const double semis = static_cast<double>(key) - ParamD(kRoot) + ParamD(kPitch);
    voice->step = fileRate_ / outRate_ * std::pow(2.0, semis / 12.0);
    const double sens = ParamD(kVelocity) / 100.0;
    voice->amp = std::pow(10.0, ParamD(kGain) / 20.0) * (1.0 - sens + sens * static_cast<double>(std::clamp(velocity, 0.0f, 1.0f)));
    voice->env = 0.0;
    voice->stage = Stage::Attack;
    voice->age = ++ages_;
}

void Sampler::NoteOff(int key) noexcept {
    for (Voice& v : voices_) {
        if (v.key == key && !v.oneShot && (v.stage == Stage::Attack || v.stage == Stage::Decay)) v.stage = Stage::Release;
    }
}

void Sampler::RenderVoices(float* left, float* right, std::uint32_t frames) noexcept {
    if (!sample_) return;
    const float* srcL = sample_->left.data();
    const float* srcR = sample_->IsMono() ? srcL : sample_->right.data();
    const std::size_t n = sample_->Frames();
    const double last = static_cast<double>(n - 1);
    const double attackStep = 1.0 / std::max(1.0, ParamD(kAttack) * 0.001 * outRate_);
    const double decayCoef = std::exp(-1.0 / std::max(1.0, ParamD(kDecay) * 0.001 * outRate_ / 4.6)); // -40 dB toward sustain in the decay time
    const double sustain = ParamD(kSustain) / 100.0;
    const double releaseCoef = std::exp(-1.0 / std::max(1.0, ParamD(kRelease) * 0.001 * outRate_ / 6.9)); // -60 dB in the release time
    const double cutCoef = std::exp(-1.0 / (kCutSeconds * outRate_ / 6.9));
    for (Voice& v : voices_) {
        if (v.stage == Stage::Off) continue;
        for (std::uint32_t i = 0; i < frames; ++i) {
            switch (v.stage) {
            case Stage::Attack:
                v.env += attackStep;
                if (v.env >= 1.0) {
                    v.env = 1.0;
                    v.stage = Stage::Decay;
                }
                break;
            case Stage::Decay: v.env = sustain + (v.env - sustain) * decayCoef; break;
            case Stage::Release: v.env *= releaseCoef; break;
            case Stage::Cut: v.env *= cutCoef; break;
            case Stage::Off: break;
            }
            if ((v.stage == Stage::Release || v.stage == Stage::Cut) && v.env < 1e-4) v.stage = Stage::Off;
            if (v.pos < 0.0 || v.pos > last) v.stage = Stage::Off; // the sample's end
            if (v.stage == Stage::Off) break;
            const auto g = static_cast<float>(v.env * v.amp);
            left[i] += g * Hermite(srcL, n, v.pos);
            right[i] += g * Hermite(srcR, n, v.pos);
            v.pos += v.reverse ? -v.step : v.step;
        }
    }
}

void Sampler::Render(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right, std::uint32_t frames) noexcept {
    std::memset(left, 0, frames * sizeof(float));
    std::memset(right, 0, frames * sizeof(float));
    if (const int key = auditionKey_.exchange(-2, std::memory_order_acquire); key != -2) {
        NoteOn(key < 0 ? static_cast<int>(std::lround(ParamD(kRoot))) : key, auditionVelocity_.load(std::memory_order_relaxed), true);
    }
    // Between events, render; at each, start or end notes (offs first at a frame).
    std::uint32_t at = 0;
    for (std::uint32_t e = 0; e < count; ++e) {
        const std::uint32_t frame = std::min(events[e].frame, frames);
        if (frame > at) {
            RenderVoices(left + at, right + at, frame - at);
            at = frame;
        }
        if (events[e].kind == audio::NoteEventKind::On) NoteOn(events[e].key, events[e].velocity, false);
        else NoteOff(events[e].key);
    }
    if (at < frames) RenderVoices(left + at, right + at, frames - at);

    int active = 0;
    const Voice* newest = nullptr;
    for (const Voice& v : voices_) {
        if (v.stage == Stage::Off) continue;
        ++active;
        if (newest == nullptr || v.age > newest->age) newest = &v;
    }
    active_.store(active, std::memory_order_relaxed);
    const double len = sample_ && sample_->Frames() > 1 ? static_cast<double>(sample_->Frames() - 1) : 1.0;
    playhead_.store(newest != nullptr ? static_cast<float>(newest->pos / len) : -1.0f, std::memory_order_relaxed);
}

} // namespace rgsdaw::dsp
