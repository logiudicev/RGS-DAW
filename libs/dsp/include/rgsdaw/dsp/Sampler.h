#pragma once
// Sampler: a channel's instrument that plays one WAV, as FL Studio's Sampler
// channel does. Steps and piano-roll notes trigger it; the key sets the pitch
// against the root key. One-shot (the default, for drums) plays the sample to
// its end whatever the note's length; otherwise the note's end starts the
// release. A new hit on the same key cuts the one still ringing (with a 5 ms
// fade), so a fast hi-hat doesn't pile up.
//
// Threads: parameters from any thread; Render on the audio thread; the sample
// itself never changes (a new sample is a new Sampler).

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/dsp/Effect.h"

#include <array>
#include <atomic>
#include <memory>

namespace rgsdaw::dsp {

class Sampler final : public audio::InstrumentProcessor, public ParamSet {
public:
    enum Param : std::size_t {
        kGain, kPitch, kRoot, kStart, kOneShot, kReverse, kAttack, kDecay, kSustain, kRelease, kVelocity, kCount
    };
    static constexpr int kVoices = 16;

    // `sample` may be null (missing file): the sampler is silent.
    Sampler(std::shared_ptr<const audio::Clip> sample, double sampleFileRate);
    const char* TypeId() const noexcept override { return "sampler"; }
    const char* Name() const noexcept override { return "Sampler"; }
    std::span<const ParamInfo> Params() const noexcept override;

    // Not on the audio thread.
    void Prepare(double outputRate);
    const audio::Clip* Sample() const noexcept { return sample_.get(); }
    double SampleFileRate() const noexcept { return fileRate_; }

    // Any thread: plays `key` at the next block as a one-shot (the browser's
    // preview, a click on the channel). Replaces an audition not yet started.
    void Audition(int key = -1, float velocity = 0.8f) noexcept; // -1: the root key

    // audio::InstrumentProcessor
    void Render(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override;

    int ActiveVoices() const noexcept { return active_.load(std::memory_order_relaxed); }
    // Sounding, or an audition waiting for the next block.
    bool Busy() const noexcept { return ActiveVoices() > 0 || auditionKey_.load(std::memory_order_relaxed) != -2; }
    // Where the newest voice is in the sample, 0..1 (for the editor's playhead), or -1.
    float Playhead() const noexcept { return playhead_.load(std::memory_order_relaxed); }

private:
    enum class Stage : std::uint8_t { Off, Attack, Decay, Release, Cut };
    struct Voice {
        Stage stage = Stage::Off;
        int key = 60;
        bool oneShot = true;
        bool reverse = false;
        double pos = 0.0;
        double step = 1.0;
        double env = 0.0;
        double amp = 1.0;
        std::uint64_t age = 0;
    };
    void NoteOn(int key, float velocity, bool forceOneShot) noexcept;
    void NoteOff(int key) noexcept;
    void RenderVoices(float* left, float* right, std::uint32_t frames) noexcept;

    std::shared_ptr<const audio::Clip> sample_;
    double fileRate_ = 48000.0;
    double outRate_ = 48000.0;
    std::array<Voice, kVoices> voices_{};
    std::uint64_t ages_ = 0;
    std::atomic<int> auditionKey_{-2}; // -2: none pending
    std::atomic<float> auditionVelocity_{0.8f};
    std::atomic<int> active_{0};
    std::atomic<float> playhead_{-1.0f};
};

} // namespace rgsdaw::dsp
