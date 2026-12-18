#pragma once
// Our built-in effects. Each is an audio::InsertProcessor with described
// parameters, so the Mixer can show knobs for any of them and the song file
// can store them by id.
//
// Threads: parameters may be set from any thread (atomics); the audio thread
// smooths toward them, so a knob turned during playback never clicks and
// never resets the effect (a reverb tail, a compressor's envelope).

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/core/Realtime.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace rgsdaw::dsp {

enum class ParamUnit : std::uint8_t { None, Db, Hz, Ms, Ratio, Percent, Choice, Toggle, Note, Semitones };

struct ParamInfo {
    const char* id;    // stored in the song file; never renamed
    const char* name;  // shown on the knob
    float min;
    float max;
    float def;
    ParamUnit unit;
    bool logScale = false;               // frequencies and times: knobs move evenly in log
    const char* const* choices = nullptr; // ParamUnit::Choice: names, min..max index
};

inline constexpr std::size_t kMaxEffectParams = 48;

// Described parameters held in atomics: what our effects and the sampler
// share, so the editor draws knobs for any of them and the song file stores
// them by id.
class ParamSet {
public:
    virtual ~ParamSet() = default;

    virtual const char* TypeId() const noexcept = 0; // "eq", "compressor", ... (song file)
    virtual const char* Name() const noexcept = 0;   // "EQ", "Compressor"
    virtual std::span<const ParamInfo> Params() const noexcept = 0;

    // Any thread. Values are clamped to the parameter's range.
    void SetParam(std::size_t index, float value) noexcept;
    float GetParam(std::size_t index) const noexcept;
    double ParamD(std::size_t index) const noexcept { return static_cast<double>(GetParam(index)); }
    int FindParam(std::string_view id) const noexcept; // -1 if none

protected:
    // Call from the constructor once Params() is valid.
    void InitParams() noexcept;

private:
    std::array<std::atomic<float>, kMaxEffectParams> params_{};
};

class Effect : public audio::InsertProcessor, public ParamSet {
public:
    ~Effect() override = default;

    void SetAutomatedParam(std::uint32_t index, float value) noexcept override { SetParam(index, value); }
    void SetBypass(bool bypass) noexcept { bypass_.store(bypass, std::memory_order_relaxed); }
    bool Bypassed() const noexcept { return bypass_.load(std::memory_order_relaxed); }
    // Meter values the editor shows (a compressor's gain reduction in dB, ...):
    // Meter peeks; TakeMeter returns the extreme since the last take and
    // starts over, so a UI reading at 30 Hz sees every hit, not one block in ten.
    virtual float Meter(int /*which*/) const noexcept { return 0.0f; }
    virtual float TakeMeter(int which) noexcept { return Meter(which); }
    virtual bool HasMeters() const noexcept { return false; } // the editor redraws only for these
    // Counts blocks actually processed (not bypassed), so the editor can tell
    // stale meters (nothing playing through it) from live ones.
    std::uint32_t BlocksProcessed() const noexcept { return processed_.load(std::memory_order_relaxed); }

    // The song's tempo, for tempo-synced effects (a delay in 1/8 notes). Any thread.
    void SetTempo(double bpm) noexcept { tempo_.store(bpm > 1.0 ? bpm : 120.0, std::memory_order_relaxed); }
    double Tempo() const noexcept { return tempo_.load(std::memory_order_relaxed); }

    // Not on the audio thread: sizes buffers. Call before Process.
    void Prepare(double sampleRate, std::uint32_t maxFrames);
    virtual void Reset() noexcept = 0;
    virtual std::uint32_t LatencyFrames() const noexcept { return 0; }
    // audio::InsertProcessor: the same whatever the block size, and whether
    // or not it is bypassed (the dry signal is delayed to match), so plugin
    // delay compensation never shifts when a bypass is switched.
    std::uint32_t LatencyAt(std::uint32_t) const noexcept final { return LatencyFrames(); }

    // audio::InsertProcessor. Bypass changes crossfade over one block.
    void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING final;

protected:
    virtual void OnPrepare(double sampleRate, std::uint32_t maxFrames) = 0;
    virtual void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING = 0;
    double SampleRate() const noexcept { return sampleRate_; }

private:
    std::atomic<bool> bypass_{false};
    std::atomic<std::uint32_t> processed_{0};
    std::atomic<double> tempo_{120.0};
    bool wasBypassed_ = false;
    double sampleRate_ = 48000.0;
    std::vector<float> dryL_, dryR_;
    // The dry signal delayed by LatencyFrames(), fed every block.
    std::vector<float> latL_, latR_;
    std::uint32_t latPos_ = 0;
    void DelayDry(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
};

struct EffectType {
    const char* id;
    const char* name;
};
// Every built-in effect, in the order the Mixer lists them.
std::span<const EffectType> EffectTypes() noexcept;
// nullptr for an unknown id. The effect still needs Prepare.
std::unique_ptr<Effect> CreateEffect(std::string_view typeId);

// Helpers.
inline float DbToGain(float db) noexcept;
inline float GainToDb(float gain) noexcept;

} // namespace rgsdaw::dsp

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {
inline float DbToGain(float db) noexcept { return std::pow(10.0f, db * 0.05f); }
// A wet effect's mix knob (0..1): dry at full up to 50%, then fading; wet
// rising to full at 50%. So 25% is the dry signal plus the effect at half
// level, and 100% is the effect alone (for a send bus).
inline void MixGains(double mix, double& dry, double& wet) noexcept {
    dry = std::min(1.0, 2.0 * (1.0 - mix));
    wet = std::min(1.0, 2.0 * mix);
}
inline float GainToDb(float gain) noexcept { return gain > 1e-9f ? 20.0f * std::log10(gain) : -180.0f; }
} // namespace rgsdaw::dsp
