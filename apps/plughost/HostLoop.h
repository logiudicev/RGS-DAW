#pragma once
// The plugin host's main thread: waits on file descriptors (the control
// socket and any the plugin registers), runs timers, runs work posted from
// other threads, and owns the window a plugin's editor is embedded in.
// Plugin formats (CLAP, VST3) map their run-loop interfaces onto this.

#include "Platform.h"

// The poll() event bits AddFd uses (POSIX; on Windows AddFd is unused).
#if RGSDAW_PLUGHOST_WIN32
#ifndef POLLIN
#define POLLIN 0x0001
#define POLLOUT 0x0004
#define POLLERR 0x0008
#define POLLHUP 0x0010
#endif
#else
#include <poll.h>
#endif

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace plughost {

class HostLoop {
public:
    HostLoop();
    ~HostLoop();
    HostLoop(const HostLoop&) = delete;
    HostLoop& operator=(const HostLoop&) = delete;

    // Main thread only.
    using TimerId = std::uint32_t;
    TimerId AddTimer(std::uint32_t periodMs, std::function<void()> callback);
    void RemoveTimer(TimerId id);
    // events: POLLIN and/or POLLOUT. The callback gets the poll revents.
    void AddFd(int fd, short events, std::function<void(short)> callback);
    void RemoveFd(int fd);

    // Any thread: runs `work` on the main thread soon.
    void Post(std::function<void()> work);

    // Editor window: a top-level window owned by this process that a plugin
    // embeds its view into (Platform.h). `handle` receives what the plugin
    // attaches to: the X11 window id, or the HWND under Wine.
    bool CreateEditorWindow(const std::string& title, int width, int height, std::uintptr_t& handle, std::string& error);
    void ResizeEditorWindow(int width, int height);
    void DestroyEditorWindow();
    bool HasEditorWindow() const noexcept { return window_ != nullptr; }
    // Called when the user closes the editor window.
    void SetOnWindowClosed(std::function<void()> callback) { onWindowClosed_ = std::move(callback); }

    // Runs until Quit is called.
    void Run();
    void Quit() { running_ = false; }
    std::thread::id MainThread() const noexcept { return mainThread_; }

private:
    struct Timer {
        std::uint32_t periodMs;
        std::chrono::steady_clock::time_point last;
        std::function<void()> callback;
    };
    struct Fd {
        short events;
        std::function<void(short)> callback;
    };
    void RunPosted();
    void PumpWindow();

    std::map<TimerId, Timer> timers_;
    TimerId nextTimer_ = 1;
    std::map<int, Fd> fds_;
    std::mutex postMutex_;
    std::vector<std::function<void()>> posted_;
    std::intptr_t wake_[2] = {-1, -1}; // POSIX: a pipe; Windows: an event in wake_[0]
    std::unique_ptr<EditorWindow> window_;
    std::function<void()> onWindowClosed_;
    bool running_ = true;
    std::thread::id mainThread_;
};

} // namespace plughost
