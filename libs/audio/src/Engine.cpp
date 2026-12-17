#include "rgsdaw/audio/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rgsdaw::audio {

namespace {
constexpr double kTwoPi = 6.283185307179586;
constexpr float kQuarterPi = 0.7853981633974483f;
} // namespace

PanGains MonoPanGains(float pan) noexcept {
    const float p = std::clamp(pan, -1.0f, 1.0f);
    const float angle = (p + 1.0f) * kQuarterPi; // 0 .. pi/2
    return {std::cos(angle), std::sin(angle)};
}

PanGains StereoBalanceGains(float pan) noexcept {
    const float p = std::clamp(pan, -1.0f, 1.0f);
    return {p > 0.0f ? 1.0f - p : 1.0f, p < 0.0f ? 1.0f + p : 1.0f};
}

Engine::Engine() = default;

Engine::~Engine() {
    // By now the device is closed, so no audio thread is running.
    RenderGraph* graph = nullptr;
    while (incoming_.TryPop(graph)) {
        delete graph;
    }
    while (retired_.TryPop(graph)) {
        delete graph;
    }
    delete current_;
}

void Engine::SetGraph(std::unique_ptr<RenderGraph> graph) {
    pending_ = std::move(graph); // a newer graph replaces one still waiting
    CollectGarbage();
}

void Engine::CollectGarbage() {
    RenderGraph* old = nullptr;
    while (retired_.TryPop(old)) {
        delete old; // inserts, takes and record streams are released here, on the UI thread
    }
    if (pending_) {
        RenderGraph* raw = pending_.get();
        if (incoming_.TryPush(std::move(raw))) {
            pending_.release();
        }
    }
}

void Engine::Play() noexcept {
    recording_.store(false, std::memory_order_release);
    rewind_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Record() noexcept {
    rewind_.store(true, std::memory_order_release);
    recording_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Stop() noexcept {
    playing_.store(false, std::memory_order_release);
    recording_.store(false, std::memory_order_release);
}

MeterReading Engine::ReadMeter() noexcept {
    return {peakLeft_.exchange(0.0f, std::memory_order_acq_rel),
            peakRight_.exchange(0.0f, std::memory_order_acq_rel)};
}

MeterReading Engine::ReadTrackMeter(std::uint32_t slot) noexcept {
    if (slot >= kMaxTrackMeters) return {};
    return {trackPeaks_[slot * 2].exchange(0.0f, std::memory_order_relaxed),
            trackPeaks_[slot * 2 + 1].exchange(0.0f, std::memory_order_relaxed)};
}

float Engine::ReadInputPeak(std::uint32_t channel) noexcept {
    return channel < kMaxInputChannels ? inputPeaks_[channel].exchange(0.0f, std::memory_order_acq_rel) : 0.0f;
}

void Engine::StoreMax(std::atomic<float>& target, float value) noexcept {
    float seen = target.load(std::memory_order_relaxed);
    while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

void Engine::SwapInNewGraph() noexcept {
    // Only take a new graph if there is room to hand the old one back;
    // otherwise keep playing the current one until the UI catches up.
    while (incoming_.SizeApprox() > 0 && retired_.SizeApprox() < kQueueSize) {
        RenderGraph* next = nullptr;
        if (!incoming_.TryPop(next)) {
            break;
        }
        if (current_ != nullptr) {
            // Carry oscillator phase and applied gain/pan over by track id, so
            // a graph swap never clicks.
            for (TrackNode& track : next->tracks) {
                for (const TrackNode& old : current_->tracks) {
                    if (old.id == track.id) {
                        track.phase = old.phase;
                        track.appliedGain = old.appliedGain;
                        track.appliedPan = old.appliedPan;
                        break;
                    }
                }
            }
            RenderGraph* finished = current_;
            retired_.TryPush(std::move(finished)); // room checked above
        }
        current_ = next;
    }
}

void Engine::RenderChunk(const float* const* inputs, std::uint32_t inputCount, std::uint32_t offset, float* left,
                         float* right, std::uint32_t frames, std::uint64_t position, bool playing,
                         bool recording) noexcept {
    RenderGraph& graph = *current_;
    float* scratchL = graph.scratchLeft.data();
    float* scratchR = graph.scratchRight.data();
    auto inputChannel = [&](std::uint32_t channel) -> const float* {
        return channel < inputCount && inputs[channel] != nullptr ? inputs[channel] + offset : nullptr;
    };

    for (TrackNode& track : graph.tracks) {
        bool audible = false;
        bool mono = true;

        if (track.source == SourceKind::TestTone) {
            if (playing) {
                const double step = kTwoPi * static_cast<double>(track.toneHz) / graph.sampleRate;
                double phase = track.phase;
                for (std::uint32_t i = 0; i < frames; ++i) {
                    scratchL[i] = track.toneLevel * static_cast<float>(std::sin(phase));
                    phase += step;
                    if (phase >= kTwoPi) phase -= kTwoPi;
                }
                track.phase = phase;
                std::memcpy(scratchR, scratchL, frames * sizeof(float));
                audible = true;
            }
        } else {
            // Live input: pick the track's channel(s). A channel the device
            // doesn't have reads as silence.
            const float* inL = inputChannel(track.inputLeft);
            const float* inR = track.stereo ? inputChannel(track.inputRight) : inL;
            mono = !track.stereo;

            if (recording && track.armed && track.record) {
                RecordStream& rec = *track.record;
                std::size_t written = 0;
                if (inL != nullptr) {
                    written = rec.left.Write(inL, frames);
                } else {
                    // Missing channel: record silence so the take stays in time.
                    std::memset(scratchL, 0, frames * sizeof(float));
                    written = rec.left.Write(scratchL, frames);
                }
                if (rec.channels > 1) {
                    if (inR != nullptr) {
                        rec.right.Write(inR, frames);
                    } else {
                        std::memset(scratchL, 0, frames * sizeof(float));
                        rec.right.Write(scratchL, frames);
                    }
                }
                if (written < frames) {
                    rec.droppedFrames.fetch_add(frames - written, std::memory_order_relaxed);
                }
            }

            if (track.monitor) {
                // Monitoring: the live input, whether or not we're playing.
                if (inL != nullptr) std::memcpy(scratchL, inL, frames * sizeof(float));
                else std::memset(scratchL, 0, frames * sizeof(float));
                if (inR != nullptr) std::memcpy(scratchR, inR, frames * sizeof(float));
                else std::memset(scratchR, 0, frames * sizeof(float));
                audible = true;
            } else if (playing && !track.armed && track.take) {
                // Playback of the recorded take, in time with the transport.
                const Clip& clip = *track.take;
                mono = clip.IsMono();
                const std::size_t total = clip.Frames();
                for (std::uint32_t i = 0; i < frames; ++i) {
                    const std::uint64_t at = position + i;
                    const bool inside = at < total;
                    scratchL[i] = inside ? clip.left[at] : 0.0f;
                    scratchR[i] = inside ? (mono ? clip.left[at] : clip.right[at]) : 0.0f;
                }
                audible = true;
            }
        }

        if (!audible) {
            continue;
        }

        if (track.insert) {
            track.insert->Process(scratchL, scratchR, frames);
        }

        // Fader, mute and pan, ramped across the chunk so changes never click.
        // Mono sources use constant-power pan: centred, both speakers get the
        // same signal at -3 dB. Stereo sources use balance.
        const float target = track.muted ? 0.0f : track.gain;
        const PanGains pan = mono ? MonoPanGains(track.pan) : StereoBalanceGains(track.pan);
        const PanGains targetLR{target * pan.left, target * pan.right};
        const PanGains startLR = track.appliedPan.left < 0.0f ? targetLR : track.appliedPan;
        const float stepL = (targetLR.left - startLR.left) / static_cast<float>(frames);
        const float stepR = (targetLR.right - startLR.right) / static_cast<float>(frames);
        float gl = startLR.left;
        float gr = startLR.right;
        float trackPeakL = 0.0f;
        float trackPeakR = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            gl += stepL;
            gr += stepR;
            const float outL = scratchL[i] * gl;
            const float outR = scratchR[i] * gr;
            left[i] += outL;
            right[i] += outR;
            trackPeakL = std::max(trackPeakL, std::fabs(outL));
            trackPeakR = std::max(trackPeakR, std::fabs(outR));
        }
        if (track.meterSlot < kMaxTrackMeters) {
            StoreMax(trackPeaks_[track.meterSlot * 2], trackPeakL);
            StoreMax(trackPeaks_[track.meterSlot * 2 + 1], trackPeakR);
        }
        track.appliedGain = target;
        track.appliedPan = targetLR;
    }
}

void Engine::Process(const float* const* inputs, std::uint32_t inputCount, float* left, float* right,
                     std::uint32_t frames) noexcept {
    SwapInNewGraph();
    std::memset(left, 0, frames * sizeof(float));
    std::memset(right, 0, frames * sizeof(float));
    blocks_.fetch_add(1, std::memory_order_relaxed);

    // Input meters run all the time, so levels can be set before recording.
    const std::uint32_t metered = std::min(inputCount, kMaxInputChannels);
    inputsSeen_.store(metered, std::memory_order_relaxed);
    for (std::uint32_t c = 0; c < metered; ++c) {
        if (inputs[c] == nullptr) continue;
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(inputs[c][i]));
        }
        StoreMax(inputPeaks_[c], peak);
    }

    const bool playing = playing_.load(std::memory_order_acquire);
    const bool recording = playing && recording_.load(std::memory_order_acquire);
    if (playing && rewind_.exchange(false, std::memory_order_acq_rel)) {
        position_.store(0, std::memory_order_relaxed);
    }
    std::uint64_t position = position_.load(std::memory_order_relaxed);

    if (current_ != nullptr) {
        // Device blocks longer than the graph's scratch size are split.
        std::uint32_t done = 0;
        while (done < frames) {
            const std::uint32_t chunk = std::min(frames - done, current_->maxBlockFrames);
            RenderChunk(inputs, inputCount, done, left + done, right + done, chunk, position + done, playing,
                        recording);
            done += chunk;
        }
    }
    if (playing) {
        position_.store(position + frames, std::memory_order_relaxed);
    }

    // Master volume, ramped across the block.
    if (current_ != nullptr && frames > 0) {
        const float target = current_->masterGain;
        const float start = appliedMasterGain_ < 0.0f ? target : appliedMasterGain_;
        if (start != 1.0f || target != 1.0f) {
            const float step = (target - start) / static_cast<float>(frames);
            float g = start;
            for (std::uint32_t i = 0; i < frames; ++i) {
                g += step;
                left[i] *= g;
                right[i] *= g;
            }
        }
        appliedMasterGain_ = target;
    }

    float peakL = 0.0f;
    float peakR = 0.0f;
    for (std::uint32_t i = 0; i < frames; ++i) {
        peakL = std::max(peakL, std::fabs(left[i]));
        peakR = std::max(peakR, std::fabs(right[i]));
    }
    StoreMax(peakLeft_, peakL);
    StoreMax(peakRight_, peakR);
}

} // namespace rgsdaw::audio
