#include "rgsdaw/plugins/RemotePlugin.h"

#include "rgsdaw/plugins/Protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>

#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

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
    plugin->fifoL_.assign(kFifoFrames, 0.0f);
    plugin->fifoR_.assign(kFifoFrames, 0.0f);
    plugin->SetBlockFrames(info.blockFrames > 0 ? info.blockFrames : info.maxFrames);

    // Shared audio block.
    const int memFd = memfd_create("rgsdaw-plugin-audio", MFD_CLOEXEC);
    if (memFd < 0 || ftruncate(memFd, sizeof(SharedAudio)) != 0) {
        error = std::string("cannot create shared memory: ") + std::strerror(errno);
        if (memFd >= 0) close(memFd);
        return nullptr;
    }
    void* mapping = mmap(nullptr, sizeof(SharedAudio), PROT_READ | PROT_WRITE, MAP_SHARED, memFd, 0);
    if (mapping == MAP_FAILED) {
        error = std::string("cannot map shared memory: ") + std::strerror(errno);
        close(memFd);
        return nullptr;
    }
    plugin->shared_ = new (mapping) SharedAudio();

    // Control socket.
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        error = std::string("cannot create control socket: ") + std::strerror(errno);
        close(memFd);
        return nullptr;
    }

    // Child gets the memory as fd 3 and its socket end as fd 4. A Windows
    // plugin's host is started through Wine, which keeps those descriptors.
    HostCommand cmd = HostCommandFor(info.hosts, info.pluginPath, {"--host", "3", "4"});
    if (!cmd.error.empty()) {
        error = cmd.error;
        close(memFd);
        close(sockets[0]);
        close(sockets[1]);
        return nullptr;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, memFd, 3);
    posix_spawn_file_actions_adddup2(&actions, sockets[1], 4);
    std::vector<char*> argv;
    for (std::string& a : cmd.argv) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env = MergeEnvironment(cmd.env);
    std::vector<char*> envp;
    for (std::string& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    const std::string exe = cmd.argv[0];
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    close(memFd);
    close(sockets[1]);
    if (spawned != 0) {
        error = "cannot start plugin host " + exe + ": " + std::strerror(spawned);
        close(sockets[0]);
        return nullptr;
    }
    plugin->pid_ = pid;
    plugin->controlFd_ = sockets[0];

    char rate[32];
    std::snprintf(rate, sizeof(rate), "%.0f", info.sampleRate);
    std::vector<std::string> load{"load", info.pluginPath, info.pluginId, rate, std::to_string(info.maxFrames)};
    if (!info.state.empty()) load.push_back(EncodeBase64(info.state));
    WriteLine(plugin->controlFd_, JoinFields(load));
    plugin->watcher_ = std::thread([raw = plugin.get()] { raw->Watch(); });
    return plugin;
}

RemotePlugin::~RemotePlugin() {
    destroying_.store(true);
    if (shared_ != nullptr) {
        shared_->stop.store(1, std::memory_order_release);
        shared_->requestSeq.fetch_add(1, std::memory_order_release);
        FutexWake(shared_->requestSeq);
    }
    if (controlFd_ >= 0) {
        shutdown(controlFd_, SHUT_RDWR); // host sees end of stream and exits
    }
    // Give the host a moment to exit cleanly, then kill it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kShutdownWaitMs);
    while (!watcherDone_.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!watcherDone_.load() && pid_ > 0) {
        kill(pid_, SIGKILL);
    }
    if (watcher_.joinable()) {
        watcher_.join();
    }
    if (controlFd_ >= 0) {
        close(controlFd_);
    }
    if (shared_ != nullptr) {
        shared_->~SharedAudio();
        munmap(shared_, sizeof(SharedAudio));
    }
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
        WriteLine(controlFd_, "editor");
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
    if (!WriteLine(controlFd_, line)) {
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
    LineReader reader(controlFd_);
    std::string line;
    if (reader.ReadLine(line, kLoadTimeoutMs)) {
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
        kill(pid_, SIGKILL);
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
    int status = 0;
    waitpid(pid_, &status, 0);
    if (!destroying_.load()) {
        const State was = GetState();
        std::string reason;
        if (WIFSIGNALED(status)) {
            const int sig = WTERMSIG(status);
            const char* name = sigabbrev_np(sig);
            reason = std::string("crashed (signal ") + std::to_string(sig) + (name ? std::string(" SIG") + name : "") + ")";
        } else {
            reason = "plugin host exited (status " + std::to_string(WEXITSTATUS(status)) + ")";
        }
        if (was != State::Failed) {
            SetState(State::Crashed, reason);
        }
    }
    watcherDone_.store(true);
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
        FutexWait(s.doneSeq, d, 5);
    }
    return true;
}

void RemotePlugin::FifoPush(const float* l, const float* r, std::uint32_t n) noexcept {
    n = std::min(n, kFifoFrames - fifoSize_);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t at = (fifoRead_ + fifoSize_ + i) % kFifoFrames;
        fifoL_[at] = l != nullptr ? l[i] : 0.0f;
        fifoR_[at] = r != nullptr ? r[i] : 0.0f;
    }
    fifoSize_ += n;
}

void RemotePlugin::FifoPop(float* l, float* r, std::uint32_t n) noexcept {
    const std::uint32_t have = std::min(n, fifoSize_);
    for (std::uint32_t i = 0; i < have; ++i) {
        l[i] = fifoL_[fifoRead_];
        r[i] = fifoR_[fifoRead_];
        fifoRead_ = (fifoRead_ + 1) % kFifoFrames;
    }
    fifoSize_ -= have;
    for (std::uint32_t i = have; i < n; ++i) l[i] = r[i] = 0.0f; // calls longer than BlockFrames
}

void RemotePlugin::Exchange(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                            std::uint32_t frames) noexcept {
    // A new block size: start the queue over, exactly that far behind.
    const std::uint32_t latency = blockFrames_.load(std::memory_order_relaxed);
    if (latency != fifoLatency_) {
        fifoLatency_ = latency;
        fifoRead_ = 0;
        fifoSize_ = 0;
        FifoPush(nullptr, nullptr, latency);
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
    if (pendingFrames_ > 0) {
        const AudioSlot& out = s.out[(n - 1) & 1u];
        if (running && haveResult && out.frames == pendingFrames_) {
            FifoPush(out.samples[0], out.samples[1], pendingFrames_);
        } else {
            FifoPush(nullptr, nullptr, pendingFrames_);
            if (running) lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        }
        pendingFrames_ = 0;
    }
    if (send) {
        pendingFrames_ = frames;
    } else {
        FifoPush(nullptr, nullptr, frames); // this block's input is lost: its output is silence
    }
    FifoPop(left, right, frames);

    if (send) {
        s.requestSeq.store(n + 1, std::memory_order_release);
        FutexWake(s.requestSeq);
        sent_ = n + 1;
    }
}

} // namespace rgsdaw::plugins
