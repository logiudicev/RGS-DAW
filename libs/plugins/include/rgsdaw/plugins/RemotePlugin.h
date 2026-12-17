#pragma once
// A plugin running in its own plughost process (ADR 0003).
//
// The DAW sees it as an InsertProcessor. Audio crosses through shared memory
// with one block of latency; the audio thread never waits for the host. If
// the host process dies, the slot goes silent, the state becomes Crashed with
// the reason, and the rest of the session keeps playing. Reloading means
// launching a new RemotePlugin.

#include "rgsdaw/audio/RenderGraph.h"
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
    int ProcessId() const noexcept { return pid_; }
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

    // audio::InsertProcessor - audio thread
    void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override;
    // We aren't told a plugin's tail, so assume a long reverb's: 4 seconds.
    std::uint32_t TailFrames() const noexcept override { return static_cast<std::uint32_t>(info_.sampleRate * 4.0); }
    // audio::InstrumentProcessor - audio thread. Silence in, note events with it.
    void Render(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override;

private:
    RemotePlugin() = default;
    void Watch();
    void Exchange(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                  std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    void SetState(State state, std::string message);
    bool StateRequest(const std::string& line, std::vector<std::string>& reply, std::string& error, int timeoutMs);

    LaunchInfo info_;
    std::function<void()> onChange_;
    int pid_ = -1;
    int controlFd_ = -1;
    SharedAudio* shared_ = nullptr;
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

    std::uint32_t sent_ = 0; // audio thread only: requests sent
    // Audio thread only: events of blocks the host was too late to take, sent
    // at the start of the next block that goes out (so no note-off is lost).
    std::array<audio::NoteEvent, audio::kMaxBlockEvents> carried_{};
    std::uint32_t carriedCount_ = 0;
    std::atomic<std::uint64_t> lateBlocks_{0};
};

} // namespace rgsdaw::plugins
