#include "HostLoop.h"

#include <algorithm>
#include <thread>

#include <unistd.h>

namespace plughost {

HostLoop::HostLoop() : mainThread_(std::this_thread::get_id()) {
    int fds[2];
    if (pipe(fds) == 0) {
        wake_[0] = fds[0];
        wake_[1] = fds[1];
    }
}

HostLoop::~HostLoop() {
    DestroyEditorWindow();
    if (wake_[0] >= 0) close(static_cast<int>(wake_[0]));
    if (wake_[1] >= 0) close(static_cast<int>(wake_[1]));
}

HostLoop::TimerId HostLoop::AddTimer(std::uint32_t periodMs, std::function<void()> callback) {
    const TimerId id = nextTimer_++;
    timers_[id] = {std::max<std::uint32_t>(periodMs, 10), std::chrono::steady_clock::now(), std::move(callback)};
    return id;
}

void HostLoop::RemoveTimer(TimerId id) { timers_.erase(id); }

void HostLoop::AddFd(int fd, short events, std::function<void(short)> callback) {
    fds_[fd] = {events, std::move(callback)};
}

void HostLoop::RemoveFd(int fd) { fds_.erase(fd); }

void HostLoop::Post(std::function<void()> work) {
    {
        std::lock_guard lock(postMutex_);
        posted_.push_back(std::move(work));
    }
    if (wake_[1] >= 0) {
        const char byte = 1;
        [[maybe_unused]] const auto n = write(static_cast<int>(wake_[1]), &byte, 1);
    }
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
    if (window_ && !window_->Pump() && onWindowClosed_) onWindowClosed_();
}

void HostLoop::Run() {
    using Clock = std::chrono::steady_clock;
    while (running_) {
        // Wait for any registered fd, the wake pipe, the next timer, and (while
        // an editor window is open) window events every 16 ms.
        std::vector<pollfd> pfds{{static_cast<int>(wake_[0]), POLLIN, 0}};
        std::vector<int> order;
        for (const auto& [fd, entry] : fds_) {
            pfds.push_back({fd, entry.events, 0});
            order.push_back(fd);
        }
        int timeout = window_ != nullptr ? 16 : -1;
        const auto now = Clock::now();
        for (const auto& [id, t] : timers_) {
            const auto due = t.last + std::chrono::milliseconds(t.periodMs);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count();
            const int wait = static_cast<int>(std::max<long long>(0, ms));
            timeout = timeout < 0 ? wait : std::min(timeout, wait);
        }
        poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout);

        if (pfds[0].revents & POLLIN) {
            char drain[64];
            [[maybe_unused]] const auto n = read(static_cast<int>(wake_[0]), drain, sizeof(drain));
        }
        RunPosted();
        // Callbacks may add or remove fds and timers, so look each one up again.
        for (std::size_t i = 1; i < pfds.size() && running_; ++i) {
            if (pfds[i].revents == 0) continue;
            const auto it = fds_.find(order[i - 1]);
            if (it != fds_.end()) {
                auto callback = it->second.callback;
                callback(pfds[i].revents);
            }
        }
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
