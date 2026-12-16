#pragma once
// The audio engine: renders the current RenderGraph into the device's output.
//
// Threads:
//   UI thread    - SetGraph, CollectGarbage, Play/Stop, ReadMeter
//   audio thread - Process (called by the device for every block)
// The two sides share only lock-free queues and atomics.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/core/Realtime.h"
#include "rgsdaw/core/SpscQueue.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace rgsdaw::audio {

struct MeterReading {
    float peakLeft = 0.0f;  // linear, highest sample since the last reading
    float peakRight = 0.0f;
};

class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // --- UI thread ---------------------------------------------------------
    // Queues a new graph. If the queue is full, keeps it and retries on the
    // next call or CollectGarbage, so the latest graph always gets through.
    void SetGraph(std::unique_ptr<RenderGraph> graph);
    // Frees graphs the audio thread has finished with; retries a pending graph.
    void CollectGarbage();
    void Play() noexcept { playing_.store(true, std::memory_order_release); }
    void Stop() noexcept { playing_.store(false, std::memory_order_release); }
    bool IsPlaying() const noexcept { return playing_.load(std::memory_order_acquire); }
    // Peaks since the previous call (resets them).
    MeterReading ReadMeter() noexcept;
    std::uint64_t BlocksProcessed() const noexcept { return blocks_.load(std::memory_order_relaxed); }

    // --- audio thread --------------------------------------------------------
    // Writes `frames` samples to each of the two output channels.
    void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;

private:
    void SwapInNewGraph() noexcept RGSDAW_NONBLOCKING;
    void RenderChunk(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    static void StoreMax(std::atomic<float>& target, float value) noexcept RGSDAW_NONBLOCKING;

    static constexpr std::size_t kQueueSize = 64;
    core::SpscQueue<RenderGraph*, kQueueSize> incoming_;  // UI -> audio
    core::SpscQueue<RenderGraph*, kQueueSize> retired_;   // audio -> UI
    std::unique_ptr<RenderGraph> pending_;                // UI side: waiting for queue space

    RenderGraph* current_ = nullptr; // owned by the audio thread while active
    std::atomic<bool> playing_{false};
    std::atomic<float> peakLeft_{0.0f};
    std::atomic<float> peakRight_{0.0f};
    std::atomic<std::uint64_t> blocks_{0};
};

} // namespace rgsdaw::audio
