// Plugin hosting IPC for Linux and macOS (and the Windows bridge, which is a
// Winelib program and so POSIX underneath). See Ipc.h.

#include "rgsdaw/plugins/Ipc.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string_view>
#include <thread>

#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#define RGSDAW_IPC_FUTEX 1
#endif

#if defined(__has_feature)
#if __has_feature(realtime_sanitizer)
#include <sanitizer/rtsan_interface.h>
#define RGSDAW_RTSAN_ACTIVE 1
#endif
#endif

extern char** environ;

namespace rgsdaw::plugins::ipc {

namespace {

int Fd(Native h) { return static_cast<int>(h); }

void SetCloexec(int fd) {
    if (fd >= 0) fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

void NoSigpipe([[maybe_unused]] int fd) {
#ifdef SO_NOSIGPIPE
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
}

} // namespace

std::string HandleText(Native h) { return std::to_string(h); }

Native ParseHandle(const std::string& text) {
    char* end = nullptr;
    const long long v = std::strtoll(text.c_str(), &end, 10);
    return end != text.c_str() ? static_cast<Native>(v) : kNone;
}

void CloseHandle(Native h) {
    if (h != kNone) close(Fd(h));
}

// --- Stream ------------------------------------------------------------------

Stream::~Stream() { Close(); }

Stream::Stream(Stream&& other) noexcept : read_(other.read_), write_(other.write_) {
    other.read_ = other.write_ = kNone;
}

Stream& Stream::operator=(Stream&& other) noexcept {
    if (this != &other) {
        Close();
        read_ = other.read_;
        write_ = other.write_;
        other.read_ = other.write_ = kNone;
    }
    return *this;
}

long Stream::Read(char* buffer, std::size_t n, int timeoutMs) {
    if (read_ == kNone) return -1;
    while (true) {
        pollfd pfd{Fd(read_), POLLIN, 0};
        const int ready = poll(&pfd, 1, timeoutMs);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return -1;
        if (ready == 0) return 0;
        const ssize_t got = read(Fd(read_), buffer, n);
        if (got < 0 && errno == EINTR) continue;
        return got > 0 ? static_cast<long>(got) : -1;
    }
}

bool Stream::Write(const char* data, std::size_t n) {
    if (write_ == kNone) return false;
    std::size_t sent = 0;
    while (sent < n) {
        // A socket: no SIGPIPE if the other side is gone. A pipe: plain write
        // (SIGPIPE is ignored where it matters, see RemotePlugin).
        ssize_t w = send(Fd(write_), data + sent, n - sent, MSG_NOSIGNAL);
        if (w < 0 && errno == ENOTSOCK) w = write(Fd(write_), data + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<std::size_t>(w);
    }
    return true;
}

void Stream::CloseWrite() {
    if (write_ == kNone) return;
    if (write_ == read_) {
        shutdown(Fd(write_), SHUT_WR); // a socket: keep reading
    } else {
        close(Fd(write_));
    }
    write_ = kNone;
}

void Stream::Close() {
    if (read_ != kNone) close(Fd(read_));
    if (write_ != kNone && write_ != read_) close(Fd(write_));
    read_ = write_ = kNone;
}

bool MakeConnection(Connection& out, std::string& error) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        error = std::string("cannot create a socket pair: ") + std::strerror(errno);
        return false;
    }
    SetCloexec(fds[0]);
    SetCloexec(fds[1]);
    NoSigpipe(fds[0]);
    NoSigpipe(fds[1]);
    out.ours = Stream(fds[0], fds[0]);
    out.childRead = out.childWrite = fds[1];
    return true;
}

bool MakePipeFromChild(Stream& ours, Native& childWrite, std::string& error) {
    int fds[2];
    if (pipe(fds) != 0) {
        error = std::string("cannot create a pipe: ") + std::strerror(errno);
        return false;
    }
    SetCloexec(fds[0]);
    SetCloexec(fds[1]);
    ours = Stream(fds[0], kNone);
    childWrite = fds[1];
    return true;
}

// --- SharedMemory ------------------------------------------------------------

std::unique_ptr<SharedMemory> SharedMemory::Create(std::size_t size, std::string& error) {
#if defined(__linux__)
    const int fd = memfd_create("rgsdaw-plugin-audio", MFD_CLOEXEC);
#else
    // No memfd: a named object, unlinked at once, so only the descriptor
    // (which the child inherits) refers to it.
    std::random_device rd;
    const std::string name = "/rgsdaw-" + std::to_string(getpid()) + "-" + std::to_string(rd());
    const int fd = shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) shm_unlink(name.c_str());
    SetCloexec(fd);
#endif
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0) {
        error = std::string("cannot create shared memory: ") + std::strerror(errno);
        if (fd >= 0) close(fd);
        return nullptr;
    }
    void* data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        error = std::string("cannot map shared memory: ") + std::strerror(errno);
        close(fd);
        return nullptr;
    }
    std::unique_ptr<SharedMemory> m(new SharedMemory());
    m->data_ = data;
    m->size_ = size;
    m->handle_ = fd;
    return m;
}

std::unique_ptr<SharedMemory> SharedMemory::Open(Native handle, std::size_t size, std::string& error) {
    void* data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd(handle), 0);
    if (data == MAP_FAILED) {
        error = std::string("cannot map shared memory: ") + std::strerror(errno);
        return nullptr;
    }
    std::unique_ptr<SharedMemory> m(new SharedMemory());
    m->data_ = data;
    m->size_ = size;
    m->handle_ = handle;
    return m;
}

SharedMemory::~SharedMemory() {
    if (data_ != nullptr) munmap(data_, size_);
    if (handle_ != kNone) close(Fd(handle_));
}

// --- Signal ------------------------------------------------------------------

std::unique_ptr<Signal> Signal::Create(std::string& error) {
    std::unique_ptr<Signal> s(new Signal());
#if !RGSDAW_IPC_FUTEX
    // A socket pair: each side wakes the other by writing a byte to its own
    // end and sleeps by polling its own end.
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        error = std::string("cannot create a signal: ") + std::strerror(errno);
        return nullptr;
    }
    for (int fd : fds) {
        SetCloexec(fd);
        NoSigpipe(fd);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
    s->handle_ = fds[0];
    s->child_ = fds[1];
#else
    (void)error; // futexes need nothing set up
#endif
    return s;
}

std::unique_ptr<Signal> Signal::Open(Native handle) {
    std::unique_ptr<Signal> s(new Signal());
    s->handle_ = handle;
#if !RGSDAW_IPC_FUTEX
    if (handle != kNone) {
        fcntl(Fd(handle), F_SETFL, fcntl(Fd(handle), F_GETFL) | O_NONBLOCK);
        NoSigpipe(Fd(handle));
    }
#endif
    return s;
}

void Signal::ChildStarted() noexcept {
    if (child_ != kNone) close(Fd(child_));
    child_ = kNone;
}

Signal::~Signal() {
    if (handle_ != kNone) close(Fd(handle_));
    if (child_ != kNone) close(Fd(child_));
}

void Signal::Wake([[maybe_unused]] std::atomic<std::uint32_t>& word) noexcept {
#if RGSDAW_IPC_FUTEX
    // FUTEX_WAKE never blocks: it wakes any sleeper on the word and returns,
    // with no allocation, lock or I/O, which is why real-time code uses it to
    // signal other threads and processes. RealtimeSanitizer flags every raw
    // syscall(), so this one call is exempted on purpose. It is the only RTSan
    // exemption in the code base (docs/PERFORMANCE-BUDGETS.md).
#if RGSDAW_RTSAN_ACTIVE
    __rtsan_disable();
#endif
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
#if RGSDAW_RTSAN_ACTIVE
    __rtsan_enable();
#endif
#else
    // A non-blocking one-byte write: if the socket is full, the other side
    // has wake-ups waiting anyway.
    const char b = 1;
    [[maybe_unused]] const auto n = send(Fd(handle_), &b, 1, MSG_NOSIGNAL | MSG_DONTWAIT);
#endif
}

void Signal::Wait(std::atomic<std::uint32_t>& word, std::uint32_t expected, int timeoutMs) noexcept {
#if RGSDAW_IPC_FUTEX
    timespec timeout{timeoutMs / 1000, static_cast<long>(timeoutMs % 1000) * 1000000L};
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAIT, expected, &timeout, nullptr, 0);
#else
    if (word.load(std::memory_order_acquire) != expected) return;
    pollfd pfd{Fd(handle_), POLLIN, 0};
    if (poll(&pfd, 1, timeoutMs) > 0) {
        char drain[64];
        while (recv(Fd(handle_), drain, sizeof drain, MSG_DONTWAIT) > 0) {
        }
    }
#endif
}

// --- Process -----------------------------------------------------------------

Native ChildHandle(const Spawn&, std::size_t index) { return static_cast<Native>(3 + index); }

namespace {

std::vector<std::string> MergedEnvironment(const std::vector<std::string>& extra) {
    std::vector<std::string> out;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const std::string_view entry(*e);
        const auto eq = entry.find('=');
        bool replaced = false;
        for (const std::string& x : extra) {
            const auto xeq = x.find('=');
            if (xeq != std::string::npos && xeq == eq && entry.compare(0, eq, x, 0, xeq) == 0) replaced = true;
        }
        if (!replaced) out.emplace_back(entry);
    }
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

const char* SignalName(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGABRT: return "SIGABRT";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    case SIGKILL: return "SIGKILL";
    case SIGTERM: return "SIGTERM";
    case SIGTRAP: return "SIGTRAP";
    default: return nullptr;
    }
}

} // namespace

Process::~Process() = default;

bool Process::Start(const Spawn& spawn, std::string& error) {
    if (spawn.argv.empty()) {
        error = "nothing to run";
        return false;
    }
    // Inherited handles go to descriptors 3, 4, ... Move them out of the way
    // first, so moving one can't overwrite another.
    std::vector<int> temps;
    for (const Native h : spawn.inherit) temps.push_back(fcntl(Fd(h), F_DUPFD_CLOEXEC, 64));
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (spawn.stdoutTo != kNone) posix_spawn_file_actions_adddup2(&actions, Fd(spawn.stdoutTo), STDOUT_FILENO);
    if (spawn.quietStderr) posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    for (std::size_t i = 0; i < temps.size(); ++i) {
        posix_spawn_file_actions_adddup2(&actions, temps[i], static_cast<int>(3 + i)); // dup2 clears close-on-exec
    }
    std::vector<std::string> args = spawn.argv;
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env = MergedEnvironment(spawn.env);
    std::vector<char*> envp;
    for (std::string& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, args[0].c_str(), &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    for (int t : temps) {
        if (t >= 0) close(t);
    }
    if (spawned != 0) {
        error = "cannot start " + args[0] + ": " + std::strerror(spawned);
        return false;
    }
    started_ = true;
    id_ = pid;
    return true;
}

bool Process::Wait(int timeoutMs) {
    if (!started_) return true;
    if (exited_) return true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (true) {
        int status = 0;
        const pid_t done = waitpid(static_cast<pid_t>(id_), &status, timeoutMs < 0 ? 0 : WNOHANG);
        if (done == static_cast<pid_t>(id_)) {
            exited_ = true;
            if (WIFSIGNALED(status)) {
                crashed_ = true;
                status_ = WTERMSIG(status);
                signalled_ = true;
            } else {
                status_ = WEXITSTATUS(status);
            }
            return true;
        }
        if (done < 0 && errno != EINTR) {
            exited_ = true; // not ours any more
            return true;
        }
        if (timeoutMs >= 0 && std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void Process::Kill() noexcept {
    if (started_ && !exited_) kill(static_cast<pid_t>(id_), SIGKILL);
}

std::string Process::HowItEnded() const {
    if (signalled_) {
        const char* name = SignalName(status_);
        return std::string("crashed (signal ") + std::to_string(status_) + (name ? std::string(" ") + name : "") + ")";
    }
    return "plugin host exited (status " + std::to_string(status_) + ")";
}

} // namespace rgsdaw::plugins::ipc
