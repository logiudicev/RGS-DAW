#include "HostLoop.h"

#include <algorithm>
#include <thread>

#include <poll.h>
#include <unistd.h>

namespace plughost {

HostLoop::HostLoop() : mainThread_(std::this_thread::get_id()) {
    if (pipe(wakePipe_) != 0) {
        wakePipe_[0] = wakePipe_[1] = -1;
    }
}

HostLoop::~HostLoop() {
    DestroyEditorWindow();
#if !RGSDAW_WINE
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_Quit();
#endif
    if (wakePipe_[0] >= 0) close(wakePipe_[0]);
    if (wakePipe_[1] >= 0) close(wakePipe_[1]);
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
    if (wakePipe_[1] >= 0) {
        const char byte = 1;
        [[maybe_unused]] const auto n = write(wakePipe_[1], &byte, 1);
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

#if !RGSDAW_WINE
bool HostLoop::CreateEditorWindow(const std::string& title, int width, int height, unsigned long& xid,
                                  std::string& error) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11"); // plugin GUIs on Linux are X11
    if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_Init(SDL_INIT_VIDEO)) {
        error = std::string("cannot open a window: ") + SDL_GetError();
        return false;
    }
    window_ = SDL_CreateWindow(title.c_str(), width, height, 0);
    if (window_ == nullptr) {
        error = std::string("cannot open a window: ") + SDL_GetError();
        return false;
    }
    xid = static_cast<unsigned long>(
        SDL_GetNumberProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (xid == 0) {
        DestroyEditorWindow();
        error = "the editor window has no X11 id";
        return false;
    }
    return true;
}

void HostLoop::ResizeEditorWindow(int width, int height) {
    if (window_ != nullptr) SDL_SetWindowSize(window_, width, height);
}

void HostLoop::DestroyEditorWindow() {
    if (window_ != nullptr) SDL_DestroyWindow(window_);
    window_ = nullptr;
}

void HostLoop::PumpWindow() {
    if (window_ == nullptr) return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED || e.type == SDL_EVENT_QUIT) {
            if (onWindowClosed_) onWindowClosed_();
            return;
        }
    }
}

#else
// The Windows bridge: editor windows of Windows plugins are not supported yet.
bool HostLoop::CreateEditorWindow(const std::string&, int, int, unsigned long&, std::string& error) {
    error = "windows of Windows plugins are not supported yet";
    return false;
}
void HostLoop::ResizeEditorWindow(int, int) {}
void HostLoop::DestroyEditorWindow() { window_ = nullptr; }
void HostLoop::PumpWindow() {}
#endif

void HostLoop::Run() {
    using Clock = std::chrono::steady_clock;
    while (running_) {
        // Wait for any registered fd, the wake pipe, the next timer, and (while
        // an editor window is open) window events every 16 ms.
        std::vector<pollfd> pfds{{wakePipe_[0], POLLIN, 0}};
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
            [[maybe_unused]] const auto n = read(wakePipe_[0], drain, sizeof(drain));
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
