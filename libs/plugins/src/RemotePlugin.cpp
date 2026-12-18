#include "rgsdaw/plugins/RemotePlugin.h"

#include "rgsdaw/plugins/Protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

namespace rgsdaw::plugins {

namespace {
constexpr int kLoadTimeoutMs = 20000;
constexpr int kShutdownWaitMs = 1500;
} // namespace

std::shared_ptr<RemotePlugin> RemotePlugin::Launch(const LaunchInfo& info, std::function<void()> onChange,
                                                   std::string& error) {
    if (info.maxFrames > kMaxBlockFrames) {
        error = "block size larger than the plugin host supports";
        return nullptr;
    }
    std::shared_ptr<RemotePlugin> plugin(new RemotePlugin());
    plugin->info_ = info;
    plugin->onChange_ = std::move(onChange);
    plugin->extraRoom_ = info.extraOutputs ? audio::kMaxExtraOutputs : 0;
    plugin->fifoChannels_ = kChannels * (1 + plugin->extraRoom_);
    plugin->fifo_.assign(static_cast<std::size_t>(plugin->fifoChannels_) * kFifoFrames, 0.0f);
    plugin->extraBuf_.assign(static_cast<std::size_t>(plugin->extraRoom_) * kChannels, std::vector<float>(kMaxBlockFrames, 0.0f));
    plugin->SetBlockFrames(info.blockFrames > 0 ? info.blockFrames : info.maxFrames);

    // Shared audio block (with room for an instrument's extra outputs), the
    // two wake-up signals and the control connection.
    const std::size_t bytes = SharedAudioBytes(plugin->extraRoom_);
    plugin->memory_ = ipc::SharedMemory::Create(bytes, error);
    if (!plugin->memory_) return nullptr;
    plugin->shared_ = new (plugin->memory_->Data()) SharedAudio();
    plugin->shared_->extraOutputs = plugin->extraRoom_;
    plugin->request_ = ipc::Signal::Create(error);
    plugin->done_ = ipc::Signal::Create(error);
    if (!plugin->request_ || !plugin->done_) return nullptr;
    ipc::Connection conn;
    if (!ipc::MakeConnection(conn, error)) return nullptr;

    // The host gets them as inherited handles, named on its command line:
    //   --host <memory> <control in> <control out> <request signal> <done signal>
    // ("-" where there is nothing to pass). A Windows plugin's host on Linux is
    // started through Wine, which keeps the descriptors.
    ipc::Spawn spawn;
    auto pass = [&](ipc::Native h) -> std::string {
        if (h == ipc::kNone) return "-";
        for (std::size_t k = 0; k < spawn.inherit.size(); ++k) {
            if (spawn.inherit[k] == h) return ipc::HandleText(ipc::ChildHandle(spawn, k));
        }
        spawn.inherit.push_back(h);
        return ipc::HandleText(ipc::ChildHandle(spawn, spawn.inherit.size() - 1));
    };
    // The memory's handle carries its size: "<handle>/<bytes>".
    const std::vector<std::string> hostArgs{"--host", pass(plugin->memory_->Handle()) + "/" + std::to_string(bytes), pass(conn.childRead), pass(conn.childWrite),
                                            pass(plugin->request_->ChildHandle()), pass(plugin->done_->ChildHandle())};
    HostCommand cmd = HostCommandFor(info.hosts, info.pluginPath, hostArgs);
    auto closeChildEnds = [&] {
        ipc::CloseHandle(conn.childRead);
        if (conn.childWrite != conn.childRead) ipc::CloseHandle(conn.childWrite);
    };
    if (!cmd.error.empty()) {
        error = cmd.error;
        closeChildEnds();
        return nullptr;
    }
    spawn.argv = cmd.argv;
    spawn.env = cmd.env;
    std::string why;
    const bool started = plugin->process_.Start(spawn, why);
    closeChildEnds();
    plugin->request_->ChildStarted();
    plugin->done_->ChildStarted();
    if (!started) {
        error = "cannot start plugin host: " + why;
        return nullptr;
    }
    plugin->control_ = std::move(conn.ours);

    char rate[32];
    std::snprintf(rate, sizeof(rate), "%.0f", info.sampleRate);
    std::vector<std::string> load{"load", info.pluginPath, info.pluginId, rate, std::to_string(info.maxFrames)};
    if (!info.state.empty()) load.push_back(EncodeBase64(info.state));
    WriteLine(plugin->control_, JoinFields(load));
    plugin->watcher_ = std::thread([raw = plugin.get()] { raw->Watch(); });
    return plugin;
}

RemotePlugin::~RemotePlugin() {
    destroying_.store(true);
    if (shared_ != nullptr) {
        shared_->stop.store(1, std::memory_order_release);
        shared_->requestSeq.fetch_add(1, std::memory_order_release);
        request_->Wake(shared_->requestSeq);
    }
    control_.CloseWrite(); // the host sees the end of the stream and exits
    // Give the host a moment to exit cleanly, then kill it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kShutdownWaitMs);
    while (watcher_.joinable() && !watcherDone_.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!watcherDone_.load()) process_.Kill();
    if (watcher_.joinable()) watcher_.join();
    control_.Close();
    if (shared_ != nullptr) shared_->~SharedAudio();
}

void RemotePlugin::SetState(State state, std::string message) {
    {
        std::lock_guard lock(messageMutex_);
        message_ = std::move(message);
    }
    state_.store(state, std::memory_order_release);
    if (!destroying_.load() && onChange_) {
        onChange_();
    }
}

std::string RemotePlugin::Message() const {
    std::lock_guard lock(messageMutex_);
    return message_;
}

std::string RemotePlugin::PluginName() const {
    std::lock_guard lock(messageMutex_);
    return pluginName_;
}

void RemotePlugin::ShowEditor() {
    if (GetState() == State::Running) {
        WriteLine(control_, "editor");
    }
}

void RemotePlugin::ReadLatency(const std::vector<std::string>& fields, std::size_t first) {
    auto number = [](const std::string& text, std::uint32_t fallback) {
        char* end = nullptr;
        const unsigned long long v = std::strtoull(text.c_str(), &end, 10);
        return end != text.c_str() && v <= 0xFFFFFFFFull ? static_cast<std::uint32_t>(v) : fallback;
    };
    if (fields.size() > first) latency_.store(number(fields[first], 0), std::memory_order_relaxed);
    if (fields.size() > first + 1) tail_.store(number(fields[first + 1], kTailUnknown), std::memory_order_relaxed);
}

std::uint32_t RemotePlugin::TailFrames() const noexcept {
    const std::uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == kTailUnknown) return static_cast<std::uint32_t>(info_.sampleRate * 4.0);
    return tail; // kTailInfinite: keep running it
}

bool RemotePlugin::StateRequest(const std::string& line, std::vector<std::string>& reply, std::string& error,
                                int timeoutMs) {
    std::lock_guard request(requestMutex_);
    if (GetState() != State::Running) {
        error = "plugin is not running";
        return false;
    }
    std::unique_lock lock(stateMutex_);
    stateReplied_ = false;
    lock.unlock();
    if (!WriteLine(control_, line)) {
        error = "cannot reach the plugin host";
        return false;
    }
    lock.lock();
    if (!stateCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return stateReplied_; })) {
        error = "plugin did not answer in time";
        return false;
    }
    reply = stateReply_;
    if (reply.size() >= 3 && reply[1] == "error") {
        error = reply[2];
        return false;
    }
    return true;
}

bool RemotePlugin::SaveState(std::string& bytes, std::string& error, int timeoutMs) {
    std::vector<std::string> reply;
    if (!StateRequest(JoinFields({"state", "get"}), reply, error, timeoutMs)) return false;
    if (reply.size() < 2 || reply[1] != "data") {
        error = "unexpected answer from the plugin host";
        return false;
    }
    if (!DecodeBase64(reply.size() >= 3 ? reply[2] : std::string(), bytes)) {
        error = "plugin host sent damaged settings";
        return false;
    }
    return true;
}

bool RemotePlugin::LoadState(const std::string& bytes, std::string& error, int timeoutMs) {
    std::vector<std::string> reply;
    if (!StateRequest(JoinFields({"state", "set", EncodeBase64(bytes)}), reply, error, timeoutMs)) return false;
    if (reply.size() < 2 || reply[1] != "loaded") {
        error = "unexpected answer from the plugin host";
        return false;
    }
    return true;
}

// Background thread: finishes loading, relays host messages, and notices
// when the host process exits.
void RemotePlugin::Watch() {
    LineReader reader(control_);
    std::string line;
    bool answered = reader.ReadLine(line, kLoadTimeoutMs);
    // The plugin's outputs come just before "ok": "outputs <name> <channels> ...".
    if (answered && SplitFields(line)[0] == "outputs") {
        const auto fields = SplitFields(line);
        std::vector<PluginOutput> outputs;
        for (std::size_t i = 1; i + 1 < fields.size(); i += 2) {
            outputs.push_back({fields[i], std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::atoi(fields[i + 1].c_str())), 1, 2)});
        }
        const auto extra = outputs.empty() ? 0u : static_cast<std::uint32_t>(outputs.size() - 1);
        {
            std::lock_guard lock(messageMutex_);
            outputs_ = std::move(outputs);
        }
        extraCount_.store(std::min(extra, extraRoom_), std::memory_order_release);
        answered = reader.ReadLine(line, kLoadTimeoutMs);
    }
    // Then its automatable parameters: "param <index> <id> <name> <default> <value> <steps>".
    {
        std::vector<PluginParam> params;
        while (answered && SplitFields(line)[0] == "param") {
            const auto f = SplitFields(line);
            if (f.size() >= 7) {
                PluginParam p;
                p.id = f[2];
                p.name = f[3];
                p.defaultValue = std::clamp(static_cast<float>(std::atof(f[4].c_str())), 0.0f, 1.0f);
                p.value = std::clamp(static_cast<float>(std::atof(f[5].c_str())), 0.0f, 1.0f);
                p.steps = static_cast<std::uint32_t>(std::max(0, std::atoi(f[6].c_str())));
                params.push_back(std::move(p));
            }
            answered = reader.ReadLine(line, kLoadTimeoutMs);
        }
        std::lock_guard lock(messageMutex_);
        params_ = std::move(params);
    }
    if (answered) {
        const auto fields = SplitFields(line);
        if (fields[0] == "ok" && fields.size() >= 2) {
            {
                std::lock_guard lock(messageMutex_);
                pluginName_ = fields[1];
            }
            ReadLatency(fields, 2);
            latencyChanged_.store(false);
            SetState(State::Running, fields[1]);
        } else {
            SetState(State::Failed, fields.size() >= 2 ? fields[1] : "plugin failed to load");
        }
    } else if (!destroying_.load()) {
        SetState(State::Failed, "plugin host did not answer in time");
        process_.Kill();
    }

    while (reader.ReadLine(line, -1)) {
        auto fields = SplitFields(line);
        if (fields[0] == "state") {
            {
                std::lock_guard lock(stateMutex_);
                stateReply_ = std::move(fields);
                stateReplied_ = true;
            }
            stateCv_.notify_all();
            continue;
        }
        if (fields[0] == "latency") {
            ReadLatency(fields, 1);
            latencyChanged_.store(true, std::memory_order_release);
            if (!destroying_.load() && onChange_) onChange_();
            continue;
        }
        if (fields[0] == "touched" && fields.size() >= 3) {
            {
                std::lock_guard lock(messageMutex_);
                const auto index = static_cast<std::uint32_t>(std::max(0, std::atoi(fields[1].c_str())));
                const float value = std::clamp(static_cast<float>(std::atof(fields[2].c_str())), 0.0f, 1.0f);
                if (index < params_.size()) {
                    params_[index].value = value;
                    touch_ = {index, value, touch_.seq + 1};
                }
            }
            if (!destroying_.load() && onChange_) onChange_();
            continue;
        }
        if (fields[0] == "changed") {
            changed_.store(true, std::memory_order_release);
            if (!destroying_.load() && onChange_) onChange_();
            continue;
        }
        if (fields.size() >= 2 && (fields[0] == "editor" || fields[0] == "error")) {
            std::lock_guard lock(messageMutex_);
            message_ = fields[0] == "editor" ? "window " + fields[1] : fields[1];
        }
        if (!destroying_.load() && onChange_) onChange_();
    }

    // Control stream ended: the host exited or crashed. Wake any state request.
    {
        std::lock_guard lock(stateMutex_);
        stateReply_ = {"state", "error", "plugin host exited"};
        stateReplied_ = true;
    }
    stateCv_.notify_all();
    process_.Wait(-1);
    if (!destroying_.load()) {
        const State was = GetState();
        if (was != State::Failed) SetState(State::Crashed, process_.HowItEnded());
    }
    watcherDone_.store(true);
}

std::vector<PluginParam> RemotePlugin::Params() const {
    std::lock_guard lock(messageMutex_);
    return params_;
}

RemotePlugin::Touch RemotePlugin::LastTouched() const {
    std::lock_guard lock(messageMutex_);
    return touch_;
}

int RemotePlugin::AutomatedParamIndex(std::string_view paramId) const {
    std::lock_guard lock(messageMutex_);
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id == paramId) return static_cast<int>(i);
    }
    return -1;
}

void RemotePlugin::SetAutomatedParam(std::uint32_t index, float value) noexcept {
    for (std::uint32_t i = 0; i < pendingParamCount_; ++i) {
        if (pendingParams_[i].index == index) {
            pendingParams_[i].value = value;
            return;
        }
    }
    if (pendingParamCount_ < pendingParams_.size()) pendingParams_[pendingParamCount_++] = {0, index, value};
}

void RemotePlugin::Process(float* left, float* right, std::uint32_t frames) noexcept {
    Exchange(nullptr, 0, left, right, frames);
}

void RemotePlugin::Render(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                          std::uint32_t frames) noexcept {
    std::memset(left, 0, frames * sizeof(float));
    std::memset(right, 0, frames * sizeof(float));
    Exchange(events, count, left, right, frames);
}

void RemotePlugin::SetBlockFrames(std::uint32_t frames) noexcept {
    blockFrames_.store(std::clamp<std::uint32_t>(frames, 1, kMaxBlockFrames), std::memory_order_relaxed);
}

bool RemotePlugin::WaitForHost(int timeoutMs) noexcept {
    SharedAudio& s = *shared_;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (std::uint32_t d = s.doneSeq.load(std::memory_order_acquire); d != sent_;
         d = s.doneSeq.load(std::memory_order_acquire)) {
        if (GetState() != State::Running || std::chrono::steady_clock::now() >= until) return false;
        done_->Wait(s.doneSeq, d, 5);
    }
    return true;
}

void RemotePlugin::FifoPush(const float* const* channels, std::uint32_t n) noexcept {
    n = std::min(n, kFifoFrames - fifoSize_);
    for (std::uint32_t c = 0; c < fifoChannels_; ++c) {
        const float* src = channels != nullptr ? channels[c] : nullptr;
        float* q = fifo_.data() + static_cast<std::size_t>(c) * kFifoFrames;
        for (std::uint32_t i = 0; i < n; ++i) q[(fifoRead_ + fifoSize_ + i) % kFifoFrames] = src != nullptr ? src[i] : 0.0f;
    }
    fifoSize_ += n;
}

void RemotePlugin::FifoPop(float* const* channels, std::uint32_t n) noexcept {
    const std::uint32_t have = std::min(n, fifoSize_);
    for (std::uint32_t c = 0; c < fifoChannels_; ++c) {
        float* dst = channels[c];
        const float* q = fifo_.data() + static_cast<std::size_t>(c) * kFifoFrames;
        for (std::uint32_t i = 0; i < have; ++i) dst[i] = q[(fifoRead_ + i) % kFifoFrames];
        for (std::uint32_t i = have; i < n; ++i) dst[i] = 0.0f; // calls longer than BlockFrames
    }
    fifoRead_ = (fifoRead_ + have) % kFifoFrames;
    fifoSize_ -= have;
}

const float* RemotePlugin::ExtraOutput(std::uint32_t output, std::uint32_t channel) const noexcept {
    if (output >= extraCount_.load(std::memory_order_acquire) || channel > 1) return nullptr;
    return extraBuf_[output * kChannels + channel].data();
}

std::vector<PluginOutput> RemotePlugin::Outputs() const {
    std::lock_guard lock(messageMutex_);
    return outputs_;
}

void RemotePlugin::Exchange(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                            std::uint32_t frames) noexcept {
    // A new block size: start the queue over, exactly that far behind.
    const std::uint32_t latency = blockFrames_.load(std::memory_order_relaxed);
    if (latency != fifoLatency_) {
        fifoLatency_ = latency;
        fifoRead_ = 0;
        fifoSize_ = 0;
        FifoPush(nullptr, latency);
        pendingFrames_ = 0; // a result still on its way would make it later still: drop it
    }
    SharedAudio& s = *shared_;
    const std::uint32_t n = sent_;
    const std::uint32_t done = s.doneSeq.load(std::memory_order_acquire);
    const bool hostKeepingUp = done + 1 >= n;            // finished request n - 2: slot n % 2 is free
    const bool haveResult = n > 0 && done == n;          // request n - 1 is finished
    const bool running = state_.load(std::memory_order_acquire) == State::Running;

    // Send this block's dry input first (we overwrite left/right next).
    const bool send = running && hostKeepingUp && frames <= kMaxBlockFrames;
    if (send) {
        AudioSlot& in = s.in[n & 1u];
        in.frames = frames;
        std::memcpy(in.samples[0], left, frames * sizeof(float));
        std::memcpy(in.samples[1], right, frames * sizeof(float));
        // Events: anything carried from late blocks first (at frame 0), then this block's.
        std::uint32_t n2 = 0;
        for (std::uint32_t i = 0; i < carriedCount_ && n2 < audio::kMaxBlockEvents; ++i) in.events[n2++] = carried_[i];
        carriedCount_ = 0;
        for (std::uint32_t i = 0; i < count && n2 < audio::kMaxBlockEvents; ++i) in.events[n2++] = events[i];
        in.eventCount = n2;
        // Automation for this block (at its start), then cleared.
        for (std::uint32_t i = 0; i < pendingParamCount_; ++i) in.params[i] = pendingParams_[i];
        in.paramCount = pendingParamCount_;
        pendingParamCount_ = 0;
    } else {
        // Not sent: keep the events for the next block that goes out. Ons
        // that no longer fit are dropped; offs are kept first.
        for (std::uint32_t i = 0; i < count; ++i) {
            audio::NoteEvent e = events[i];
            e.frame = 0;
            if (carriedCount_ < audio::kMaxBlockEvents) {
                carried_[carriedCount_++] = e;
            } else if (e.kind == audio::NoteEventKind::Off) {
                for (std::uint32_t j = 0; j < carriedCount_; ++j) {
                    if (carried_[j].kind == audio::NoteEventKind::On) {
                        carried_[j] = e;
                        break;
                    }
                }
            }
        }
    }

    // Last request's processed audio joins the queue; if it isn't there,
    // silence of the same length takes its place, so timing never slips.
    // All the block's outputs go in together (main, then the extra ones the
    // plugin fills), so they come out together.
    const std::uint32_t extras = extraCount_.load(std::memory_order_acquire);
    if (pendingFrames_ > 0) {
        const std::uint32_t slot = (n - 1) & 1u;
        const AudioSlot& out = s.out[slot];
        if (running && haveResult && out.frames == pendingFrames_) {
            const float* chans[kChannels * (1 + audio::kMaxExtraOutputs)] = {out.samples[0], out.samples[1]};
            if (const ExtraOutSlot* x = ExtraOut(s, slot)) {
                for (std::uint32_t c = 0; c < extras * kChannels; ++c) chans[kChannels + c] = x->samples[c];
            }
            FifoPush(chans, pendingFrames_);
        } else {
            FifoPush(nullptr, pendingFrames_);
            if (running) lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        }
        pendingFrames_ = 0;
    }
    if (send) {
        pendingFrames_ = frames;
    } else {
        FifoPush(nullptr, frames); // this block's input is lost: its output is silence
    }
    float* dest[kChannels * (1 + audio::kMaxExtraOutputs)] = {left, right};
    for (std::uint32_t c = 0; c < extraRoom_ * kChannels; ++c) dest[kChannels + c] = extraBuf_[c].data();
    FifoPop(dest, frames);

    if (send) {
        s.requestSeq.store(n + 1, std::memory_order_release);
        request_->Wake(s.requestSeq);
        sent_ = n + 1;
    }
}

} // namespace rgsdaw::plugins
