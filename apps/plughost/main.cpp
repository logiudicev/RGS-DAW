// plughost: runs plugins outside the DAW process (ADR 0003).
//
//   plughost --scan <file.clap>       list the plugins in a file, then "done"
//   plughost --host <shm fd> <socket fd>
//       Load one plugin (sent over the socket), process audio through the
//       shared memory block, show its window on request. Exits when the
//       socket closes. If the plugin crashes, only this process dies.
//
// Linux only for milestone 1 (futexes, memfd, X11 windows via SDL).

#include "rgsdaw/plugins/Protocol.h"
#include "rgsdaw/plugins/SharedAudio.h"

#include <SDL3/SDL.h>
#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <dlfcn.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace rgsdaw::plugins;

namespace {

// --- Loading a .clap file ------------------------------------------------------

struct ClapLibrary {
    void* handle = nullptr;
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;

    bool Open(const std::string& path, std::string& error) {
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
            error = std::string("cannot open plugin: ") + dlerror();
            return false;
        }
        entry = static_cast<const clap_plugin_entry_t*>(dlsym(handle, "clap_entry"));
        if (entry == nullptr) {
            error = "not a CLAP plugin (no clap_entry)";
            return false;
        }
        if (!clap_version_is_compatible(entry->clap_version)) {
            error = "incompatible CLAP version";
            entry = nullptr;
            return false;
        }
        if (!entry->init(path.c_str())) {
            error = "plugin entry failed to initialise";
            entry = nullptr;
            return false;
        }
        factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
        if (factory == nullptr) {
            error = "plugin has no plugin factory";
            return false;
        }
        return true;
    }

    ~ClapLibrary() {
        if (entry != nullptr) entry->deinit();
        if (handle != nullptr) dlclose(handle);
    }
};

std::string JoinFeatures(const char* const* features) {
    std::string out;
    for (int i = 0; features != nullptr && features[i] != nullptr; ++i) {
        if (!out.empty()) out += ",";
        out += features[i];
    }
    return out;
}

int Scan(const char* path) {
    ClapLibrary library;
    std::string error;
    if (!library.Open(path, error)) {
        std::printf("%s\n", JoinFields({"error", error}).c_str());
        std::printf("done\n");
        return 0;
    }
    const std::uint32_t count = library.factory->get_plugin_count(library.factory);
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* d = library.factory->get_plugin_descriptor(library.factory, i);
        if (d == nullptr || d->id == nullptr) continue;
        std::printf("%s\n", JoinFields({"plugin", d->id, d->name ? d->name : d->id, d->vendor ? d->vendor : "",
                                        d->version ? d->version : "", JoinFeatures(d->features)})
                                .c_str());
    }
    std::printf("done\n");
    std::fflush(stdout);
    return 0;
}

// --- Hosting one plugin -------------------------------------------------------

class Host {
public:
    Host(SharedAudio* shared, int controlFd) : shared_(shared), control_(controlFd), reader_(controlFd) {
        mainThread_ = std::this_thread::get_id();
        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = "RGS-DAW";
        host_.vendor = "Squashed Bug Games";
        host_.url = "https://github.com/logiudicev/RGS-DAW";
        host_.version = "0.0.1";
        host_.get_extension = &Host::GetExtension;
        host_.request_restart = [](const clap_host_t*) {};
        host_.request_process = [](const clap_host_t*) {};
        host_.request_callback = [](const clap_host_t* h) {
            auto* self = static_cast<Host*>(h->host_data);
            self->callbackRequested_.store(true);
            self->WakeMain();
        };
        if (pipe(wakePipe_) != 0) {
            wakePipe_[0] = wakePipe_[1] = -1;
        }
    }

    int Run() {
        std::string line;
        if (!reader_.ReadLine(line, 30000)) {
            return 1;
        }
        const auto f = SplitFields(line);
        if (f.size() < 5 || f[0] != "load") {
            Reply({"error", "expected a load command"});
            return 1;
        }
        std::string error;
        if (!Load(f[1], f[2], std::atof(f[3].c_str()), static_cast<std::uint32_t>(std::atoi(f[4].c_str())), error)) {
            Reply({"error", error});
            return 1;
        }
        Reply({"ok", pluginName_});
        audioThread_ = std::thread([this] { AudioLoop(); });
        MainLoop();
        Shutdown();
        return 0;
    }

private:
    // CLAP host callbacks ------------------------------------------------------
    static const void* GetExtension(const clap_host_t* h, const char* id) {
        auto* self = static_cast<Host*>(h->host_data);
        if (std::strcmp(id, CLAP_EXT_LOG) == 0) return &self->log_;
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &self->threadCheck_;
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &self->timers_;
        if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0) return &self->fds_;
        if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &self->gui_;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &self->params_;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &self->latency_;
        return nullptr;
    }

    static Host* Self(const clap_host_t* h) { return static_cast<Host*>(h->host_data); }

    clap_host_log_t log_{[](const clap_host_t*, clap_log_severity severity, const char* msg) {
        std::fprintf(stderr, "plughost [plugin log %d]: %s\n", static_cast<int>(severity), msg);
    }};
    clap_host_thread_check_t threadCheck_{
        [](const clap_host_t* h) { return std::this_thread::get_id() == Self(h)->mainThread_; },
        [](const clap_host_t* h) { return std::this_thread::get_id() == Self(h)->audioThreadId_.load(); }};
    clap_host_timer_support_t timers_{
        [](const clap_host_t* h, std::uint32_t periodMs, clap_id* id) {
            Host* self = Self(h);
            *id = self->nextTimerId_++;
            self->timerList_[*id] = {std::max<std::uint32_t>(periodMs, 10), Clock::now()};
            return true;
        },
        [](const clap_host_t* h, clap_id id) { return Self(h)->timerList_.erase(id) > 0; }};
    clap_host_posix_fd_support_t fds_{
        [](const clap_host_t* h, int fd, clap_posix_fd_flags_t flags) {
            Self(h)->fdList_[fd] = flags;
            return true;
        },
        [](const clap_host_t* h, int fd, clap_posix_fd_flags_t flags) {
            Self(h)->fdList_[fd] = flags;
            return true;
        },
        [](const clap_host_t* h, int fd) { return Self(h)->fdList_.erase(fd) > 0; }};
    clap_host_gui_t gui_{
        [](const clap_host_t*) {},
        [](const clap_host_t* h, std::uint32_t w, std::uint32_t hgt) {
            Host* self = Self(h);
            if (self->window_ != nullptr) SDL_SetWindowSize(self->window_, static_cast<int>(w), static_cast<int>(hgt));
            return true;
        },
        [](const clap_host_t*) { return true; },
        [](const clap_host_t*) { return true; },
        [](const clap_host_t* h, bool) { Self(h)->editorClosedByPlugin_ = true; }};
    clap_host_params_t params_{[](const clap_host_t*, clap_param_rescan_flags) {},
                               [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
                               [](const clap_host_t*) {}};
    clap_host_latency_t latency_{[](const clap_host_t*) {}};

    // Setup ---------------------------------------------------------------------
    bool Load(const std::string& path, const std::string& id, double sampleRate, std::uint32_t maxFrames,
              std::string& error) {
        if (!library_.Open(path, error)) return false;
        plugin_ = library_.factory->create_plugin(library_.factory, &host_, id.c_str());
        if (plugin_ == nullptr) {
            error = "plugin " + id + " not found in " + path;
            return false;
        }
        if (!plugin_->init(plugin_)) {
            error = "plugin failed to initialise";
            return false;
        }
        pluginName_ = plugin_->desc->name ? plugin_->desc->name : id;

        // Milestone 1 takes stereo effects and instruments: a stereo main
        // output, and either no input or a stereo (or mono) main input.
        const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
        if (ports != nullptr) {
            clap_audio_port_info_t info{};
            if (ports->count(plugin_, false) == 0 || !ports->get(plugin_, 0, false, &info) || info.channel_count != 2) {
                error = "only plugins with a stereo output are supported in this version";
                return false;
            }
            inputChannels_ = 0;
            if (ports->count(plugin_, true) > 0 && ports->get(plugin_, 0, true, &info)) {
                inputChannels_ = std::min<std::uint32_t>(info.channel_count, 2);
            }
        }
        if (!plugin_->activate(plugin_, sampleRate, 1, maxFrames)) {
            error = "plugin failed to activate";
            return false;
        }
        active_ = true;
        return true;
    }

    // Audio thread ------------------------------------------------------------------
    void AudioLoop() {
        audioThreadId_.store(std::this_thread::get_id());
        bool started = false;
        std::uint32_t handled = 0;
        clap_input_events_t inEvents{nullptr, [](const clap_input_events_t*) -> std::uint32_t { return 0; },
                                     [](const clap_input_events_t*, std::uint32_t) -> const clap_event_header_t* { return nullptr; }};
        clap_output_events_t outEvents{nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};
        std::int64_t steadyTime = 0;

        while (true) {
            const std::uint32_t requested = shared_->requestSeq.load(std::memory_order_acquire);
            if (shared_->stop.load(std::memory_order_acquire) != 0) break;
            if (requested == handled) {
                FutexWait(shared_->requestSeq, handled, 100);
                continue;
            }
            if (!started) {
                started = plugin_->start_processing(plugin_);
            }
            const std::uint32_t slot = handled & 1u;
            AudioSlot& in = shared_->in[slot];
            AudioSlot& out = shared_->out[slot];
            const std::uint32_t frames = in.frames;
            float* inPtrs[2] = {in.samples[0], inputChannels_ == 1 ? in.samples[0] : in.samples[1]};
            float* outPtrs[2] = {out.samples[0], out.samples[1]};
            clap_audio_buffer_t inBuffer{inPtrs, nullptr, std::max<std::uint32_t>(inputChannels_, 1), 0, 0};
            clap_audio_buffer_t outBuffer{outPtrs, nullptr, 2, 0, 0};
            clap_process_t process{};
            process.steady_time = steadyTime;
            process.frames_count = frames;
            process.audio_inputs = inputChannels_ > 0 ? &inBuffer : nullptr;
            process.audio_inputs_count = inputChannels_ > 0 ? 1 : 0;
            process.audio_outputs = &outBuffer;
            process.audio_outputs_count = 1;
            process.in_events = &inEvents;
            process.out_events = &outEvents;
            if (started) {
                plugin_->process(plugin_, &process);
            } else {
                std::memset(out.samples[0], 0, frames * sizeof(float));
                std::memset(out.samples[1], 0, frames * sizeof(float));
            }
            out.frames = frames;
            steadyTime += frames;
            ++handled;
            shared_->doneSeq.store(handled, std::memory_order_release);
        }
        if (started) plugin_->stop_processing(plugin_);
    }

    // Main thread ---------------------------------------------------------------------
    using Clock = std::chrono::steady_clock;
    struct Timer {
        std::uint32_t periodMs;
        Clock::time_point last;
    };

    void WakeMain() {
        if (wakePipe_[1] >= 0) {
            const char byte = 1;
            [[maybe_unused]] const auto n = write(wakePipe_[1], &byte, 1);
        }
    }

    void MainLoop() {
        while (true) {
            // Wait for: control messages, wake-ups, plugin fds, the next timer,
            // and (while the window is open) window events.
            std::vector<pollfd> fds{{control_, POLLIN, 0}, {wakePipe_[0], POLLIN, 0}};
            for (const auto& [fd, flags] : fdList_) {
                short events = 0;
                if (flags & CLAP_POSIX_FD_READ) events |= POLLIN;
                if (flags & CLAP_POSIX_FD_WRITE) events |= POLLOUT;
                fds.push_back({fd, events, 0});
            }
            int timeout = window_ != nullptr ? 16 : -1;
            const auto now = Clock::now();
            for (const auto& [id, t] : timerList_) {
                const auto due = t.last + std::chrono::milliseconds(t.periodMs);
                const int ms = static_cast<int>(std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count()));
                timeout = timeout < 0 ? ms : std::min(timeout, ms);
            }
            poll(fds.data(), static_cast<nfds_t>(fds.size()), timeout);

            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                std::string line;
                while (reader_.TryReadLine(line)) {
                    HandleCommand(line);
                }
                if (fds[0].revents & (POLLHUP | POLLERR)) return; // DAW went away
                char probe;
                if (recv(control_, &probe, 1, MSG_PEEK | MSG_DONTWAIT) == 0) return;
            }
            if (fds[1].revents & POLLIN) {
                char drain[64];
                [[maybe_unused]] const auto n = read(wakePipe_[0], drain, sizeof(drain));
            }
            if (callbackRequested_.exchange(false)) {
                plugin_->on_main_thread(plugin_);
            }
            if (!fdList_.empty()) {
                const auto* pfd = static_cast<const clap_plugin_posix_fd_support_t*>(plugin_->get_extension(plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
                for (std::size_t i = 2; i < fds.size() && pfd != nullptr; ++i) {
                    clap_posix_fd_flags_t flags = 0;
                    if (fds[i].revents & POLLIN) flags |= CLAP_POSIX_FD_READ;
                    if (fds[i].revents & POLLOUT) flags |= CLAP_POSIX_FD_WRITE;
                    if (fds[i].revents & (POLLERR | POLLHUP)) flags |= CLAP_POSIX_FD_ERROR;
                    if (flags != 0) pfd->on_fd(plugin_, fds[i].fd, flags);
                }
            }
            if (!timerList_.empty()) {
                const auto* ts = static_cast<const clap_plugin_timer_support_t*>(plugin_->get_extension(plugin_, CLAP_EXT_TIMER_SUPPORT));
                const auto t = Clock::now();
                std::vector<clap_id> due;
                for (auto& [id, timer] : timerList_) {
                    if (t - timer.last >= std::chrono::milliseconds(timer.periodMs)) {
                        timer.last = t;
                        due.push_back(id);
                    }
                }
                for (const clap_id id : due) {
                    if (ts != nullptr) ts->on_timer(plugin_, id);
                }
            }
            PumpWindow();
        }
    }

    void HandleCommand(const std::string& line) {
        const auto f = SplitFields(line);
        if (f[0] == "editor") {
            std::string error;
            if (window_ != nullptr || floatingGui_) {
                Reply({"editor", "shown"});
            } else if (OpenEditor(error)) {
                Reply({"editor", "shown"});
            } else {
                Reply({"error", error});
            }
        }
    }

    bool OpenEditor(std::string& error) {
        const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin_->get_extension(plugin_, CLAP_EXT_GUI));
        if (gui == nullptr) {
            error = pluginName_ + " has no window";
            return false;
        }
        // Floating first: the plugin owns its own top-level window.
        if (gui->is_api_supported(plugin_, CLAP_WINDOW_API_X11, true) && gui->create(plugin_, CLAP_WINDOW_API_X11, true)) {
            gui->suggest_title(plugin_, pluginName_.c_str());
            gui->show(plugin_);
            floatingGui_ = true;
            return true;
        }
        if (!gui->is_api_supported(plugin_, CLAP_WINDOW_API_X11, false)) {
            error = pluginName_ + " has no X11 window";
            return false;
        }
        // Embedded: we make a top-level X11 window (XWayland on Wayland) and
        // the plugin draws into it.
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
        if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_Init(SDL_INIT_VIDEO)) {
            error = std::string("cannot open a window: ") + SDL_GetError();
            return false;
        }
        if (!gui->create(plugin_, CLAP_WINDOW_API_X11, false)) {
            error = pluginName_ + " failed to create its window";
            return false;
        }
        std::uint32_t w = 640;
        std::uint32_t h = 400;
        gui->get_size(plugin_, &w, &h);
        window_ = SDL_CreateWindow(pluginName_.c_str(), static_cast<int>(w), static_cast<int>(h), 0);
        const auto xid = static_cast<unsigned long>(
            SDL_GetNumberProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
        clap_window_t parent{};
        parent.api = CLAP_WINDOW_API_X11;
        parent.x11 = xid;
        if (window_ == nullptr || xid == 0 || !gui->set_parent(plugin_, &parent)) {
            gui->destroy(plugin_);
            if (window_) SDL_DestroyWindow(window_);
            window_ = nullptr;
            error = pluginName_ + " could not attach its window";
            return false;
        }
        gui->show(plugin_);
        return true;
    }

    void CloseEditor() {
        const auto* gui = static_cast<const clap_plugin_gui_t*>(plugin_->get_extension(plugin_, CLAP_EXT_GUI));
        if (gui != nullptr && (window_ != nullptr || floatingGui_)) {
            gui->hide(plugin_);
            gui->destroy(plugin_);
        }
        if (window_ != nullptr) SDL_DestroyWindow(window_);
        window_ = nullptr;
        floatingGui_ = false;
        Reply({"editor", "closed"});
    }

    void PumpWindow() {
        if (editorClosedByPlugin_) {
            editorClosedByPlugin_ = false;
            CloseEditor();
            return;
        }
        if (window_ == nullptr) return;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED || e.type == SDL_EVENT_QUIT) {
                CloseEditor();
                return;
            }
        }
    }

    void Shutdown() {
        if (window_ != nullptr || floatingGui_) CloseEditor();
        shared_->stop.store(1, std::memory_order_release);
        shared_->requestSeq.fetch_add(1, std::memory_order_release);
        FutexWake(shared_->requestSeq);
        if (audioThread_.joinable()) audioThread_.join();
        if (plugin_ != nullptr) {
            if (active_) plugin_->deactivate(plugin_);
            plugin_->destroy(plugin_);
        }
        if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_Quit();
    }

    void Reply(const std::vector<std::string>& fields) { WriteLine(control_, JoinFields(fields)); }

    SharedAudio* shared_;
    int control_;
    LineReader reader_;
    clap_host_t host_{};
    ClapLibrary library_;
    const clap_plugin_t* plugin_ = nullptr;
    std::string pluginName_;
    std::uint32_t inputChannels_ = 2;
    bool active_ = false;
    std::thread audioThread_;
    std::thread::id mainThread_;
    std::atomic<std::thread::id> audioThreadId_{};
    std::atomic<bool> callbackRequested_{false};
    int wakePipe_[2] = {-1, -1};
    clap_id nextTimerId_ = 1;
    std::map<clap_id, Timer> timerList_;
    std::map<int, clap_posix_fd_flags_t> fdList_;
    SDL_Window* window_ = nullptr;
    bool floatingGui_ = false;
    bool editorClosedByPlugin_ = false;
};

int HostMode(int shmFd, int controlFd) {
    void* mapping = mmap(nullptr, sizeof(SharedAudio), PROT_READ | PROT_WRITE, MAP_SHARED, shmFd, 0);
    if (mapping == MAP_FAILED) {
        WriteLine(controlFd, JoinFields({"error", "plugin host cannot map shared memory"}));
        return 1;
    }
    auto* shared = static_cast<SharedAudio*>(mapping);
    if (shared->magic != kSharedAudioMagic || shared->version != kSharedAudioVersion) {
        WriteLine(controlFd, JoinFields({"error", "plugin host version mismatch"}));
        return 1;
    }
    Host host(shared, controlFd);
    return host.Run();
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--scan") == 0) {
        return Scan(argv[2]);
    }
    if (argc == 4 && std::strcmp(argv[1], "--host") == 0) {
        return HostMode(std::atoi(argv[2]), std::atoi(argv[3]));
    }
    std::fprintf(stderr, "usage: plughost --scan <file.clap> | --host <shm fd> <socket fd>\n");
    return 2;
}
