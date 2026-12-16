#include "rgsdaw/audio/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rgsdaw::audio {

namespace {
constexpr double kTwoPi = 6.283185307179586;
} // namespace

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
        delete old; // inserts' shared_ptrs are released here, on the UI thread
    }
    if (pending_) {
        RenderGraph* raw = pending_.get();
        if (incoming_.TryPush(std::move(raw))) {
            pending_.release();
        }
    }
}

MeterReading Engine::ReadMeter() noexcept {
    return {peakLeft_.exchange(0.0f, std::memory_order_acq_rel),
            peakRight_.exchange(0.0f, std::memory_order_acq_rel)};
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
            // Carry oscillator phase and applied gain over by track id, so a
            // graph swap never clicks.
            for (TrackNode& track : next->tracks) {
                for (const TrackNode& old : current_->tracks) {
                    if (old.id == track.id) {
                        track.phase = old.phase;
                        track.appliedGain = old.appliedGain;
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

void Engine::RenderChunk(float* left, float* right, std::uint32_t frames) noexcept {
    RenderGraph& graph = *current_;
    float* scratchL = graph.scratchLeft.data();
    float* scratchR = graph.scratchRight.data();

    for (TrackNode& track : graph.tracks) {
        // Source: sine tone.
        const double step = kTwoPi * static_cast<double>(track.toneHz) / graph.sampleRate;
        double phase = track.phase;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float sample = track.toneLevel * static_cast<float>(std::sin(phase));
            scratchL[i] = sample;
            scratchR[i] = sample;
            phase += step;
            if (phase >= kTwoPi) {
                phase -= kTwoPi;
            }
        }
        track.phase = phase;

        if (track.insert) {
            track.insert->Process(scratchL, scratchR, frames);
        }

        // Fader and mute, ramped across the chunk so changes never click.
        const float target = track.muted ? 0.0f : track.gain;
        const float start = track.appliedGain < 0.0f ? target : track.appliedGain;
        const float delta = (target - start) / static_cast<float>(frames);
        float gain = start;
        for (std::uint32_t i = 0; i < frames; ++i) {
            gain += delta;
            left[i] += scratchL[i] * gain;
            right[i] += scratchR[i] * gain;
        }
        track.appliedGain = target;
    }
}

void Engine::Process(float* left, float* right, std::uint32_t frames) noexcept {
    SwapInNewGraph();
    std::memset(left, 0, frames * sizeof(float));
    std::memset(right, 0, frames * sizeof(float));
    blocks_.fetch_add(1, std::memory_order_relaxed);

    if (current_ == nullptr || !playing_.load(std::memory_order_acquire)) {
        return;
    }

    // Device blocks longer than the graph's scratch size are split.
    std::uint32_t done = 0;
    while (done < frames) {
        const std::uint32_t chunk = std::min(frames - done, current_->maxBlockFrames);
        RenderChunk(left + done, right + done, chunk);
        done += chunk;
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
