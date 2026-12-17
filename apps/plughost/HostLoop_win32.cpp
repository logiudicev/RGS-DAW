// The plugin host's main loop on native Windows: waits for posted work, the
// next timer and window messages (MsgWaitForMultipleObjects) in place of
// poll(). File descriptors don't exist here: AddFd keeps them but nothing
// fires (Windows plugins don't use CLAP's POSIX fd support or VST3's Linux
// run loop). See HostLoop.h.

#include "HostLoop.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <thread>

namespace plughost {

namespace {
HANDLE WakeEvent(const std::intptr_t* wake) { return reinterpret_cast<HANDLE>(wake[0]); }
} // namespace

HostLoop::HostLoop() : mainThread_(std::this_thread::get_id()) {
    wake_[0] = reinterpret_cast<std::intptr_t>(CreateEventW(nullptr, FALSE, FALSE, nullptr));
}

HostLoop::~HostLoop() {
    DestroyEditorWindow();
    if (wake_[0] != 0 && wake_[0] != -1) CloseHandle(WakeEvent(wake_));
}

HostLoop::TimerId HostLoop::AddTimer(std::uint32_t periodMs, std::function<void()> callback) {
    const TimerId id = nextTimer_++;
    timers_[id] = {std::max<std::uint32_t>(periodMs, 10), std::chrono::steady_clock::now(), std::move(callback)};
    return id;
}

void HostLoop::RemoveTimer(TimerId id) { timers_.erase(id); }

void HostLoop::AddFd(int fd, short events, std::function<void(short)> callback) { fds_[fd] = {events, std::move(callback)}; }

void HostLoop::RemoveFd(int fd) { fds_.erase(fd); }

void HostLoop::Post(std::function<void()> work) {
    {
        std::lock_guard lock(postMutex_);
        posted_.push_back(std::move(work));
    }
    SetEvent(WakeEvent(wake_));
}

void HostLoop::RunPosted() {
    std::vector<std::function<void()>> work;
    {
        std::lock_guard lock(postMutex_);
        work.swap(posted_);
    }
    for (auto& w : work) w();
}

bool HostLoop::CreateEditorWindow(const std::string& title, int width, int height, std::uintptr_t& handle,
                                  std::string& error) {
    window_ = EditorWindow::Create(title, width, height, error);
    if (!window_) return false;
    handle = window_->Handle();
    return true;
}

void HostLoop::ResizeEditorWindow(int width, int height) {
    if (window_) window_->Resize(width, height);
}

void HostLoop::DestroyEditorWindow() { window_.reset(); }

void HostLoop::PumpWindow() {
    if (window_) {
        if (!window_->Pump() && onWindowClosed_) onWindowClosed_();
        return;
    }
    // No window of ours, but a floating plugin window may be open: its
    // messages come to this thread too.
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void HostLoop::Run() {
    using Clock = std::chrono::steady_clock;
    while (running_) {
        DWORD timeout = INFINITE;
        const auto now = Clock::now();
        for (const auto& [id, t] : timers_) {
            const auto due = t.last + std::chrono::milliseconds(t.periodMs);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count();
            const auto wait = static_cast<DWORD>(std::max<long long>(0, ms));
            timeout = std::min(timeout, wait);
        }
        HANDLE wake = WakeEvent(wake_);
        MsgWaitForMultipleObjects(1, &wake, FALSE, timeout, QS_ALLINPUT);

        RunPosted();
        const auto t = Clock::now();
        std::vector<TimerId> due;
        for (auto& [id, timer] : timers_) {
            if (t - timer.last >= std::chrono::milliseconds(timer.periodMs)) {
                timer.last = t;
                due.push_back(id);
            }
        }
        for (const TimerId id : due) {
            const auto it = timers_.find(id);
            if (it != timers_.end()) {
                auto callback = it->second.callback;
                callback();
            }
        }
        PumpWindow();
    }
}

} // namespace plughost
