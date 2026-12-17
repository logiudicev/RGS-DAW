#include "rgsdaw/plugins/RemotePlugin.h"

#include "rgsdaw/plugins/Protocol.h"

#include <chrono>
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

void RemotePlugin::Exchange(const audio::NoteEvent* events, std::uint32_t count, float* left, float* right,
                            std::uint32_t frames) noexcept {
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

    // Output last block's processed audio, or silence if it isn't there.
    const AudioSlot& out = s.out[(n - 1) & 1u];
    if (running && haveResult && out.frames == frames) {
        std::memcpy(left, out.samples[0], frames * sizeof(float));
        std::memcpy(right, out.samples[1], frames * sizeof(float));
    } else {
        std::memset(left, 0, frames * sizeof(float));
        std::memset(right, 0, frames * sizeof(float));
        if (running && n > 0) {
            lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (send) {
        s.requestSeq.store(n + 1, std::memory_order_release);
        FutexWake(s.requestSeq);
        sent_ = n + 1;
    }
}

} // namespace rgsdaw::plugins
