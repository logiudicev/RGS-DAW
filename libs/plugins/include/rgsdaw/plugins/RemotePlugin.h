#pragma once
// A plugin running in its own plughost process (ADR 0003).
//
// The DAW sees it as an InsertProcessor. Audio crosses through shared memory
// with one block of latency: a fixed number of frames (BlockFrames), so calls
// of different sizes (a block split at a loop point) stay in time. The audio
// thread never waits for the host. If
// the host process dies, the slot goes silent, the state becomes Crashed with
// the reason, and the rest of the session keeps playing. Reloading means
// launching a new RemotePlugin.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/plugins/Ipc.h"
#include "rgsdaw/plugins/PluginHosts.h"
#include "rgsdaw/plugins/SharedAudio.h"

#include <array>
#include <condition_variable>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rgsdaw::plugins {

struct LaunchInfo {
    PluginHosts hosts;          // plughost, or the Windows bridge for Windows plugins
    std::string pluginPath;     // .clap file
    std::string pluginId;
    double sampleRate = 48000.0;
    std::uint32_t maxFrames = 2048;
    std::string state;          // saved settings to restore before the first block (raw bytes; may be empty)
    // The plugin's output is this many frames late (the trip through the
    // host process), whatever the size of each call: the device's block.
    // 0: maxFrames. Calls must not be longer than this.
    std::uint32_t blockFrames = 0;
    // An instrument: room for its outputs beyond the main one (a drum kit's
    // kick, snare, overheads...), up to audio::kMaxExtraOutputs. Effects
    // leave it off and stay small.
    bool extraOutputs = false;
};

// One of a plugin's audio outputs, main first: the plugin's name for it and
// 1 (mono) or 2 channels.
struct PluginOutput {
    std::string name;
    std::uint32_t channels = 2;
    bool operator==(const PluginOutput&) const = default;
};

// A parameter the DAW can automate: its id (stored in songs), name, values
// normalized 0..1 (default, and the latest known) and steps (0: continuous).
struct PluginParam {
    std::string id;
    std::string name;
    float defaultValue = 0.0f;
    float value = 0.0f;
    std::uint32_t steps = 0;
};

class RemotePlugin final : public audio::InsertProcessor, public audio::InstrumentProcessor {
public:
    enum class State { Starting, Running, Crashed, Failed };

    // Starts the host process and returns at once; loading continues in the
    // background. onChange is called (from a background thread) whenever the
    // state or message changes; use it to wake the UI.
    static std::shared_ptr<RemotePlugin> Launch(const LaunchInfo& info, std::function<void()> onChange,
                                                std::string& error);
    ~RemotePlugin() override;

    State GetState() const noexcept { return state_.load(std::memory_order_acquire); }
    std::string Message() const;   // plugin name when running, reason when not
    std::string PluginName() const;
    // Every audio output the plugin has, main first (known once Running).
    std::vector<PluginOutput> Outputs() const;
    // Its automatable parameters, in the host's order (known once Running).
    std::vector<PluginParam> Params() const;
    // The parameter last moved in the plugin's window: its index and value,
    // and a count that goes up with every touch (0: none yet).
    struct Touch {
        std::uint32_t index = 0;
        float value = 0.0f;
        std::uint64_t seq = 0;
    };
    Touch LastTouched() const;
    long ProcessId() const noexcept { return process_.Id(); }
    std::uint64_t LateBlocks() const noexcept { return lateBlocks_.load(std::memory_order_relaxed); }
    // True when the host has finished every block sent so far. Call only from
    // the thread that calls Process (tests use it to step block by block).
    bool AllSentBlocksDone() const noexcept {
        return shared_->doneSeq.load(std::memory_order_acquire) == sent_;
    }

    // Asks the host to show the plugin's window. The answer arrives as a
    // message (e.g. "editor shown", or an error).
    void ShowEditor();

    // The plugin's settings, as raw bytes for the song folder. Blocks the
    // calling thread (never the audio thread) until the host answers, up to
    // timeoutMs. Fails if the plugin isn't running.
    bool SaveState(std::string& bytes, std::string& error, int timeoutMs = 5000);
    // Restores settings into the running plugin. Same rules as SaveState.
    bool LoadState(const std::string& bytes, std::string& error, int timeoutMs = 5000);
    // True once since the last call if the plugin reported that its settings
    // changed (onChange is called too).
    bool TakeChanged() noexcept { return changed_.exchange(false, std::memory_order_acq_rel); }
    // True once since the last call if the plugin's latency or tail changed
    // (the graph's delay compensation needs rebuilding).
    bool TakeLatencyChanged() noexcept { return latencyChanged_.exchange(false, std::memory_order_acq_rel); }
    // What the plugin reports (frames), without our one block.
    std::uint32_t PluginLatency() const noexcept { return latency_.load(std::memory_order_relaxed); }

    // audio::InsertProcessor - audio thread
    void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override;
    // The plugin's reported tail; when it doesn't say, a long reverb's (4 s).
    std::uint32_t TailFrames() const noexcept override;
    // One block (the trip through the host process) plus the plugin's own.
    // The graph's block size doesn't matter: ours is set by SetBlockFrames.
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override {
        return blockFrames_.load(std::memory_order_relaxed) + latency_.load(std::memory_order_relaxed);
    }
    // UI thread, while no graph is playing it at another size: the block
    // size it will be called with (at most), which is also its trip latency.
    // The audio thread picks it up at its next call (starting over, silent).
    void SetBlockFrames(std::uint32_t frames) noexcept;
    std::uint32_t BlockFrames() const noexcept { return blockFrames_.load(std::memory_order_relaxed); }
    // Offline rendering (stem export, faster than real time): call before
    // each block so the host has finished the previous one and nothing plays
    // as silence. Blocks up to timeoutMs; false if it timed out. Never on a
    // real-time audio thread, and only from the thread that calls Process.
    bool WaitForHost(int timeoutMs) noexcept;
    static constexpr std::uint32_t kTailUnknown = 0xFFFFFFFEu;
    static constexpr std::uint32_t kTailInfinite = 0xFFFFFFFFu;
    // audio::InstrumentProcessor - audio thread. Silence in, note events with it.
    void Render(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override;
    // The outputs after the main one that reach the DAW (an instrument's, up
    // to kMaxExtraOutputs), each as late as the main output: after Render,
    // the same frames.
    std::uint32_t ExtraOutputCount() const noexcept override { return extraCount_.load(std::memory_order_acquire); }
    const float* ExtraOutput(std::uint32_t output, std::uint32_t channel) const noexcept override;
    // Automation (both roles): audio thread, a parameter's value for the next
    // block sent; UI thread, a parameter's index by id.
    void SetAutomatedParam(std::uint32_t index, float value) noexcept override;
    int AutomatedParamIndex(std::string_view paramId) const override;

private:
    RemotePlugin() = default;
    void Watch();
    void Exchange(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                  std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    void SetState(State state, std::string message);
    bool StateRequest(const std::string& line, std::vector<std::string>& reply, std::string& error, int timeoutMs);

    LaunchInfo info_;
    std::function<void()> onChange_;
    ipc::Process process_;
    ipc::Stream control_;
    std::unique_ptr<ipc::SharedMemory> memory_;
    std::unique_ptr<ipc::Signal> request_; // DAW -> host: a block to process
    std::unique_ptr<ipc::Signal> done_;    // host -> DAW: a block is done
    SharedAudio* shared_ = nullptr;        // in memory_
    std::thread watcher_;
    std::atomic<bool> watcherDone_{false};
    std::atomic<bool> destroying_{false};
    std::atomic<State> state_{State::Starting};
    mutable std::mutex messageMutex_; // UI and watcher threads only, never audio
    std::string message_;
    std::string pluginName_;

    // State requests: one at a time (requestMutex_); the watcher thread hands
    // the "state ..." answer over through stateReply_.
    std::mutex requestMutex_;
    std::mutex stateMutex_;
    std::condition_variable stateCv_;
    std::vector<std::string> stateReply_;
    bool stateReplied_ = false;
    std::atomic<bool> changed_{false};
    std::atomic<std::uint32_t> latency_{0};
    std::atomic<std::uint32_t> tail_{kTailUnknown};
    std::atomic<bool> latencyChanged_{false};
    void ReadLatency(const std::vector<std::string>& fields, std::size_t first);

    std::uint32_t sent_ = 0; // audio thread only: requests sent
    // Audio thread only: processed audio waiting to go out, kept exactly
    // fifoLatency_ frames behind the input.
    std::atomic<std::uint32_t> blockFrames_{0};
    // Every output's channels (main L/R, then 2 per extra output), each
    // kFifoFrames long: one queue position for all, so they stay aligned.
    std::uint32_t fifoChannels_ = 2;
    std::vector<float> fifo_;            // fifoChannels_ * kFifoFrames, sized at launch
    std::vector<std::vector<float>> extraBuf_; // audio thread: this block's extra outputs (2 per output)
    std::uint32_t extraRoom_ = 0;        // extra outputs the shared block has room for
    std::atomic<std::uint32_t> extraCount_{0}; // extra outputs the plugin fills (<= extraRoom_)
    std::vector<PluginOutput> outputs_;  // guarded by messageMutex_
    std::vector<PluginParam> params_;    // guarded by messageMutex_
    Touch touch_;                        // guarded by messageMutex_
    std::uint32_t fifoRead_ = 0;
    std::uint32_t fifoSize_ = 0;
    std::uint32_t fifoLatency_ = 0xFFFFFFFFu; // not started
    std::uint32_t pendingFrames_ = 0; // frames of the request whose result comes next
    static constexpr std::uint32_t kFifoFrames = 4 * kMaxBlockFrames;
    // channels: fifoChannels_ pointers (any may be null: silence), or null for all silent.
    void FifoPush(const float* const* channels, std::uint32_t n) noexcept RGSDAW_NONBLOCKING;
    void FifoPop(float* const* channels, std::uint32_t n) noexcept RGSDAW_NONBLOCKING;
    // Audio thread only: events of blocks the host was too late to take, sent
    // at the start of the next block that goes out (so no note-off is lost).
    std::array<audio::NoteEvent, audio::kMaxBlockEvents> carried_{};
    std::uint32_t carriedCount_ = 0;
    // Audio thread only: automation waiting for the next block that goes out
    // (one entry per parameter: the newest value wins).
    std::array<audio::ParamEvent, audio::kMaxBlockParamEvents> pendingParams_{};
    std::uint32_t pendingParamCount_ = 0;
    std::atomic<std::uint64_t> lateBlocks_{0};
};

} // namespace rgsdaw::plugins
