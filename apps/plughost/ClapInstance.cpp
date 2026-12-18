// CLAP plugins in plughost.

#include "PluginInstance.h"
#include "Platform.h"

#include "rgsdaw/plugins/Protocol.h"

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>
#include <limits>
#include <map>
#include <thread>


// CLAP callbacks written as lambdas need CLAP_ABI where it changes anything:
// the Wine bridge (ms_abi on a Linux compiler). MSVC rejects a calling
// convention on a lambda, and on x64 Windows there is only one anyway.
#if defined(_MSC_VER)
#define RGSDAW_LAMBDA_ABI
#else
#define RGSDAW_LAMBDA_ABI CLAP_ABI
#endif

namespace plughost {

namespace {

using rgsdaw::plugins::JoinFields;

struct ClapLibrary {
    std::unique_ptr<Library> handle;
    const clap_plugin_entry_t* entry = nullptr;
    const clap_plugin_factory_t* factory = nullptr;

    bool Open(const std::string& path, std::string& error) {
        handle = Library::Open(path, error);
        if (!handle) return false;
        entry = static_cast<const clap_plugin_entry_t*>(handle->Symbol("clap_entry"));
        if (entry == nullptr) {
            error = "not a CLAP plugin (no clap_entry)";
            return false;
        }
        if (!clap_version_is_compatible(entry->clap_version)) {
            error = "incompatible CLAP version";
            entry = nullptr;
            return false;
        }
        if (!entry->init(PluginSidePath(path).c_str())) {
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
        handle.reset();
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

class ClapInstance final : public PluginInstance {
public:
    explicit ClapInstance(HostLoop& loop) : loop_(loop) {
        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = "RGS-DAW";
        host_.vendor = "Squashed Bug Games";
        host_.url = "https://github.com/logiudicev/RGS-DAW";
        host_.version = "0.0.1";
        host_.get_extension = &ClapInstance::GetExtension;
        host_.request_restart = [](const clap_host_t*) RGSDAW_LAMBDA_ABI {};
        host_.request_process = [](const clap_host_t*) RGSDAW_LAMBDA_ABI {};
        host_.request_callback = [](const clap_host_t* h) RGSDAW_LAMBDA_ABI {
            ClapInstance* self = Self(h);
            self->loop_.Post([self] {
                if (self->plugin_ != nullptr) self->plugin_->on_main_thread(self->plugin_);
            });
        };
    }

    ~ClapInstance() override {
        if (EditorOpen()) CloseEditor();
        if (plugin_ != nullptr) {
            if (active_) plugin_->deactivate(plugin_);
            plugin_->destroy(plugin_);
        }
    }

    bool Load(const std::string& path, const std::string& id, double sampleRate, std::uint32_t maxFrames,
              std::string& error) override {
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
        name_ = plugin_->desc->name ? plugin_->desc->name : id;
        // Stereo main output required; the main input is optional (instruments).
        // Every output port is on in CLAP: a drum kit's kick, snare, overheads...
        // each gets a buffer; the first kMaxExtraOutputs after the main one go
        // to the DAW, the rest to scratch.
        const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
        outputs_.assign(1, OutputInfo{"Main", 2});
        portChannels_.assign(1, 2);
        if (ports != nullptr) {
            clap_audio_port_info_t info{};
            if (ports->count(plugin_, false) == 0 || !ports->get(plugin_, 0, false, &info) || info.channel_count != 2) {
                error = "only plugins with a stereo output are supported in this version";
                return false;
            }
            if (info.name[0] != '\0') outputs_[0].name = info.name;
            const std::uint32_t outCount = ports->count(plugin_, false);
            for (std::uint32_t i = 1; i < outCount; ++i) {
                clap_audio_port_info_t extra{};
                if (!ports->get(plugin_, i, false, &extra)) extra.channel_count = 2;
                const std::uint32_t channels = std::max<std::uint32_t>(1, extra.channel_count);
                portChannels_.push_back(channels);
                std::string portName = extra.name[0] != '\0' ? std::string(extra.name) : "Out " + std::to_string(i + 1);
                outputs_.push_back({portName, std::min<std::uint32_t>(channels, 2)});
            }
            inputChannels_ = 0;
            if (ports->count(plugin_, true) > 0 && ports->get(plugin_, 0, true, &info)) {
                inputChannels_ = std::min<std::uint32_t>(info.channel_count, 2);
            }
        }
        // Buffers for every output port, and pointer lists: set up once, not on the audio thread.
        std::uint32_t scratchChannels = 0;
        for (std::size_t i = 1; i < portChannels_.size(); ++i) scratchChannels += portChannels_[i];
        scratch_.assign(static_cast<std::size_t>(scratchChannels) * maxFrames, 0.0f);
        portPtrs_.clear();
        for (std::uint32_t channels : portChannels_) portPtrs_.emplace_back(channels, nullptr);
        outBuffers_.assign(portChannels_.size(), clap_audio_buffer_t{});
        maxFrames_ = maxFrames;
        // Note input: CLAP note events when the plugin takes them, else MIDI.
        noteDialect_ = 0;
        if (const auto* notes = static_cast<const clap_plugin_note_ports_t*>(plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
            notes != nullptr && notes->count(plugin_, true) > 0) {
            clap_note_port_info_t np{};
            if (notes->get(plugin_, 0, true, &np)) {
                if (np.supported_dialects & CLAP_NOTE_DIALECT_CLAP) noteDialect_ = CLAP_NOTE_DIALECT_CLAP;
                else if (np.supported_dialects & CLAP_NOTE_DIALECT_MIDI) noteDialect_ = CLAP_NOTE_DIALECT_MIDI;
            }
        }
        if (!plugin_->activate(plugin_, sampleRate, 1, maxFrames)) {
            error = "plugin failed to activate";
            return false;
        }
        active_ = true;
        ReadParams();
        return true;
    }

    std::vector<ParamInfo> Params() const override {
        std::vector<ParamInfo> out;
        const auto* ext = ParamsExt();
        for (const ClapParam& p : clapParams_) {
            double now = p.def;
            if (ext != nullptr) ext->get_value(plugin_, p.id, &now);
            ParamInfo info;
            info.id = std::to_string(p.id);
            info.name = p.name;
            info.defaultValue = p.Normalize(p.def);
            info.value = p.Normalize(now);
            info.steps = p.stepped ? static_cast<std::uint32_t>(std::max(1.0, p.max - p.min)) : 0u;
            out.push_back(std::move(info));
        }
        return out;
    }

    std::string Name() const override { return name_; }
    std::uint32_t InputChannels() const override { return inputChannels_; }

    bool StartProcessing() override {
        audioThread_.store(std::this_thread::get_id());
        return plugin_->start_processing(plugin_);
    }

    void Process(float* const* in, float* const* out, float* const* extraOut, std::uint32_t extraCount, std::uint32_t frames,
                 const rgsdaw::audio::NoteEvent* events, std::uint32_t eventCount, const rgsdaw::audio::ParamEvent* params,
                 std::uint32_t paramCount) override {
        eventCount_ = 0;
        // Notes and automation, merged in frame order (CLAP wants events sorted by time).
        std::uint32_t pi = 0;
        auto pushParamsUpTo = [&](std::uint32_t frame) {
            for (; pi < paramCount && params[pi].frame <= frame; ++pi) {
                const rgsdaw::audio::ParamEvent& pe = params[pi];
                if (pe.index >= clapParams_.size() || eventCount_ >= events_.size()) continue;
                const ClapParam& cp = clapParams_[pe.index];
                ClapEvent& ce = events_[eventCount_++];
                ce.param = {};
                ce.param.header = {sizeof(clap_event_param_value_t), std::min(pe.frame, frames ? frames - 1 : 0u), CLAP_CORE_EVENT_SPACE_ID,
                                   CLAP_EVENT_PARAM_VALUE, 0};
                ce.param.param_id = cp.id;
                ce.param.cookie = cp.cookie;
                ce.param.note_id = -1;
                ce.param.port_index = -1;
                ce.param.channel = -1;
                ce.param.key = -1;
                ce.param.value = cp.Plain(static_cast<double>(pe.value));
            }
        };
        for (std::uint32_t i = 0; i < eventCount && noteDialect_ != 0; ++i) {
            const rgsdaw::audio::NoteEvent& e = events[i];
            pushParamsUpTo(e.frame);
            if (eventCount_ >= events_.size()) break;
            const bool on = e.kind == rgsdaw::audio::NoteEventKind::On;
            ClapEvent& ce = events_[eventCount_++];
            if (noteDialect_ == CLAP_NOTE_DIALECT_CLAP) {
                ce.note = {};
                ce.note.header = {sizeof(clap_event_note_t), e.frame, CLAP_CORE_EVENT_SPACE_ID,
                                  static_cast<std::uint16_t>(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
                ce.note.note_id = -1;
                ce.note.port_index = 0;
                ce.note.channel = 0;
                ce.note.key = e.key;
                ce.note.velocity = on ? static_cast<double>(e.velocity) : 0.0;
            } else {
                ce.midi = {};
                ce.midi.header = {sizeof(clap_event_midi_t), e.frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
                ce.midi.port_index = 0;
                const int vel = on ? std::clamp(static_cast<int>(e.velocity * 127.0f + 0.5f), 1, 127) : 0;
                ce.midi.data[0] = static_cast<std::uint8_t>(on ? 0x90 : 0x80);
                ce.midi.data[1] = e.key;
                ce.midi.data[2] = static_cast<std::uint8_t>(vel);
            }
        }
        pushParamsUpTo(0xFFFFFFFFu);
        float* inPtrs[2] = {in != nullptr ? in[0] : nullptr, in != nullptr ? in[inputChannels_ > 1 ? 1 : 0] : nullptr};
        clap_audio_buffer_t inBuffer{inPtrs, nullptr, std::max<std::uint32_t>(inputChannels_, 1), 0, 0};
        // Main output into out; extra ports into extraOut (as many as the DAW
        // takes), the rest into scratch.
        std::size_t scratchAt = 0;
        for (std::size_t p = 0; p < portChannels_.size(); ++p) {
            auto& ptrs = portPtrs_[p];
            const std::uint32_t channels = portChannels_[p];
            for (std::uint32_t c = 0; c < channels; ++c) {
                if (p == 0) {
                    ptrs[c] = out[std::min<std::uint32_t>(c, 1)];
                } else if (p - 1 < extraCount && c < 2) {
                    ptrs[c] = extraOut[(p - 1) * 2 + c];
                } else {
                    ptrs[c] = scratch_.data() + scratchAt;
                    scratchAt += maxFrames_;
                }
            }
            outBuffers_[p] = clap_audio_buffer_t{ptrs.data(), nullptr, channels, 0, 0};
        }
        clap_process_t process{};
        process.steady_time = steadyTime_;
        process.frames_count = frames;
        process.audio_inputs = inputChannels_ > 0 ? &inBuffer : nullptr;
        process.audio_inputs_count = inputChannels_ > 0 ? 1 : 0;
        process.audio_outputs = outBuffers_.data();
        process.audio_outputs_count = static_cast<std::uint32_t>(outBuffers_.size());
        process.in_events = &inEvents_;
        process.out_events = &outEvents_;
        plugin_->process(plugin_, &process);
        // A mono extra output: its one channel into both.
        for (std::uint32_t o = 0; o < extraCount && o + 1 < portChannels_.size(); ++o) {
            if (portChannels_[o + 1] == 1) std::memcpy(extraOut[o * 2 + 1], extraOut[o * 2], frames * sizeof(float));
        }
        steadyTime_ += frames;
    }

    std::vector<OutputInfo> Outputs() const override { return outputs_; }

    void StopProcessing() override { plugin_->stop_processing(plugin_); }

    bool OpenEditor(std::string& error) override {
        const auto* gui = Gui();
        if (gui == nullptr) {
            error = name_ + " has no window";
            return false;
        }
        // Floating first: the plugin owns its own top-level window.
        const char* api = ClapWindowApi(); // X11 on Linux, Cocoa on macOS, Win32 on Windows and the bridge
        if (gui->is_api_supported(plugin_, api, true) && gui->create(plugin_, api, true)) {
            gui->suggest_title(plugin_, name_.c_str());
            gui->show(plugin_);
            floating_ = true;
            return true;
        }
        if (!gui->is_api_supported(plugin_, api, false)) {
            error = name_ + " has no " + api + " window";
            return false;
        }
        if (!gui->create(plugin_, api, false)) {
            error = name_ + " failed to create its window";
            return false;
        }
        std::uint32_t w = 640;
        std::uint32_t h = 400;
        gui->get_size(plugin_, &w, &h);
        std::uintptr_t handle = 0;
        if (!loop_.CreateEditorWindow(name_, static_cast<int>(w), static_cast<int>(h), handle, error)) {
            gui->destroy(plugin_);
            return false;
        }
        clap_window_t parent{};
        parent.api = api;
        if (std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0) {
            parent.win32 = reinterpret_cast<clap_hwnd>(handle);
        } else if (std::strcmp(api, CLAP_WINDOW_API_COCOA) == 0) {
            parent.cocoa = reinterpret_cast<clap_nsview>(handle);
        } else {
            parent.x11 = static_cast<clap_xwnd>(handle);
        }
        if (!gui->set_parent(plugin_, &parent)) {
            gui->destroy(plugin_);
            loop_.DestroyEditorWindow();
            error = name_ + " could not attach its window";
            return false;
        }
        gui->show(plugin_);
        embedded_ = true;
        // The user closing our window closes the editor (and tells the DAW).
        loop_.SetOnWindowClosed([this] {
            CloseEditor();
            if (onEditorClosed_) onEditorClosed_();
        });
        return true;
    }

    bool EditorOpen() const override { return floating_ || embedded_; }

    std::uint32_t LatencyFrames() const override {
        const auto* ext = static_cast<const clap_plugin_latency_t*>(plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
        return ext != nullptr ? ext->get(plugin_) : 0;
    }

    std::uint32_t TailFrames() const override {
        const auto* ext = static_cast<const clap_plugin_tail_t*>(plugin_->get_extension(plugin_, CLAP_EXT_TAIL));
        if (ext == nullptr) return kTailUnknown;
        const std::uint32_t tail = ext->get(plugin_);
        return tail == std::numeric_limits<std::uint32_t>::max() ? kTailInfinite : std::min(tail, kTailUnknown - 1);
    }

    bool SaveState(std::string& data, std::string& error) override {
        const auto* state = static_cast<const clap_plugin_state_t*>(plugin_->get_extension(plugin_, CLAP_EXT_STATE));
        data.clear();
        if (state == nullptr) return true; // nothing to save: the plugin keeps no settings
        clap_ostream_t stream{&data, [](const clap_ostream_t* s, const void* buffer, std::uint64_t size) RGSDAW_LAMBDA_ABI
                                         -> std::int64_t {
                                  static_cast<std::string*>(s->ctx)->append(static_cast<const char*>(buffer),
                                                                            static_cast<std::size_t>(size));
                                  return static_cast<std::int64_t>(size);
                              }};
        if (!state->save(plugin_, &stream)) {
            error = name_ + " could not save its settings";
            return false;
        }
        return true;
    }

    bool LoadState(const std::string& data, std::string& error) override {
        const auto* state = static_cast<const clap_plugin_state_t*>(plugin_->get_extension(plugin_, CLAP_EXT_STATE));
        if (state == nullptr) {
            if (data.empty()) return true;
            error = name_ + " cannot load saved settings";
            return false;
        }
        struct Reader {
            const std::string* data;
            std::size_t at;
        } reader{&data, 0};
        clap_istream_t stream{&reader, [](const clap_istream_t* s, void* buffer, std::uint64_t size) RGSDAW_LAMBDA_ABI
                                           -> std::int64_t {
                                  auto* r = static_cast<Reader*>(s->ctx);
                                  const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(size),
                                                                              r->data->size() - r->at);
                                  std::memcpy(buffer, r->data->data() + r->at, n);
                                  r->at += n;
                                  return static_cast<std::int64_t>(n);
                              }};
        if (!state->load(plugin_, &stream)) {
            error = name_ + " rejected its saved settings";
            return false;
        }
        return true;
    }

    void CloseEditor() override {
        const auto* gui = Gui();
        if (gui != nullptr && EditorOpen()) {
            gui->hide(plugin_);
            gui->destroy(plugin_);
        }
        if (embedded_) loop_.DestroyEditorWindow();
        floating_ = embedded_ = false;
    }

private:
    // An automatable parameter, as the DAW indexes it.
    struct ClapParam {
        clap_id id = 0;
        void* cookie = nullptr;
        double min = 0.0, max = 1.0, def = 0.0;
        bool stepped = false;
        std::string name;
        double Normalize(double plain) const { return max > min ? std::clamp((plain - min) / (max - min), 0.0, 1.0) : 0.0; }
        double Plain(double normalized) const {
            const double v = min + std::clamp(normalized, 0.0, 1.0) * (max - min);
            return stepped ? std::round(v) : v;
        }
    };
    const clap_plugin_params_t* ParamsExt() const {
        return static_cast<const clap_plugin_params_t*>(plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
    }
    void ReadParams() {
        clapParams_.clear();
        paramById_.clear();
        const auto* ext = ParamsExt();
        if (ext == nullptr) return;
        const std::uint32_t count = ext->count(plugin_);
        for (std::uint32_t i = 0; i < count && clapParams_.size() < kMaxParams; ++i) {
            clap_param_info_t info{};
            if (!ext->get_info(plugin_, i, &info)) continue;
            if ((info.flags & CLAP_PARAM_IS_AUTOMATABLE) == 0 || (info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) != 0) continue;
            ClapParam p;
            p.id = info.id;
            p.cookie = info.cookie;
            p.min = info.min_value;
            p.max = info.max_value;
            p.def = info.default_value;
            p.stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
            p.name = info.module[0] != '\0' ? std::string(info.module) + " " + info.name : std::string(info.name);
            paramById_.emplace_back(info.id, static_cast<std::uint32_t>(clapParams_.size()));
            clapParams_.push_back(std::move(p));
        }
        std::sort(paramById_.begin(), paramById_.end());
    }
    // Audio or main thread, no allocation: the index of a param id, or -1.
    int IndexOf(clap_id id) const noexcept {
        const auto it = std::lower_bound(paramById_.begin(), paramById_.end(), std::pair<clap_id, std::uint32_t>{id, 0});
        return it != paramById_.end() && it->first == id ? static_cast<int>(it->second) : -1;
    }
    static constexpr std::size_t kMaxParams = 4096;

    static ClapInstance* Self(const clap_host_t* h) { return static_cast<ClapInstance*>(h->host_data); }
    const clap_plugin_gui_t* Gui() const {
        return static_cast<const clap_plugin_gui_t*>(plugin_->get_extension(plugin_, CLAP_EXT_GUI));
    }

    static const void* CLAP_ABI GetExtension(const clap_host_t* h, const char* id) {
        ClapInstance* self = Self(h);
        if (std::strcmp(id, CLAP_EXT_LOG) == 0) return &self->log_;
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &self->threadCheck_;
        if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &self->timers_;
#if !RGSDAW_PLUGHOST_WIN32
        if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0) return &self->fds_; // POSIX only (and Wine's POSIX side)
#endif
        if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &self->gui_;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &self->hostParams_;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &self->latency_;
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &self->state_;
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &self->tail_;
        return nullptr;
    }

    // Host extensions, mapped onto HostLoop.
    clap_host_log_t log_{[](const clap_host_t*, clap_log_severity severity, const char* msg) RGSDAW_LAMBDA_ABI {
        std::fprintf(stderr, "plughost [plugin log %d]: %s\n", static_cast<int>(severity), msg);
    }};
    clap_host_thread_check_t threadCheck_{
        [](const clap_host_t* h) RGSDAW_LAMBDA_ABI { return std::this_thread::get_id() == Self(h)->loop_.MainThread(); },
        [](const clap_host_t* h) RGSDAW_LAMBDA_ABI { return std::this_thread::get_id() == Self(h)->audioThread_.load(); }};
    clap_host_timer_support_t timers_{
        [](const clap_host_t* h, std::uint32_t periodMs, clap_id* id) RGSDAW_LAMBDA_ABI {
            ClapInstance* self = Self(h);
            const clap_id clapId = self->nextTimer_++;
            self->timerIds_[clapId] = self->loop_.AddTimer(periodMs, [self, clapId] {
                const auto* ts = static_cast<const clap_plugin_timer_support_t*>(
                    self->plugin_->get_extension(self->plugin_, CLAP_EXT_TIMER_SUPPORT));
                if (ts != nullptr) ts->on_timer(self->plugin_, clapId);
            });
            *id = clapId;
            return true;
        },
        [](const clap_host_t* h, clap_id id) RGSDAW_LAMBDA_ABI {
            ClapInstance* self = Self(h);
            const auto it = self->timerIds_.find(id);
            if (it == self->timerIds_.end()) return false;
            self->loop_.RemoveTimer(it->second);
            self->timerIds_.erase(it);
            return true;
        }};
    static short ToPoll(clap_posix_fd_flags_t flags) {
        short events = 0;
        if (flags & CLAP_POSIX_FD_READ) events |= POLLIN;
        if (flags & CLAP_POSIX_FD_WRITE) events |= POLLOUT;
        return events;
    }
    static bool CLAP_ABI WatchFd(const clap_host_t* h, int fd, clap_posix_fd_flags_t flags) {
        ClapInstance* self = Self(h);
        self->loop_.AddFd(fd, ToPoll(flags), [self, fd](short revents) {
            clap_posix_fd_flags_t f = 0;
            if (revents & POLLIN) f |= CLAP_POSIX_FD_READ;
            if (revents & POLLOUT) f |= CLAP_POSIX_FD_WRITE;
            if (revents & (POLLERR | POLLHUP)) f |= CLAP_POSIX_FD_ERROR;
            const auto* pfd = static_cast<const clap_plugin_posix_fd_support_t*>(
                self->plugin_->get_extension(self->plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
            if (pfd != nullptr && f != 0) pfd->on_fd(self->plugin_, fd, f);
        });
        return true;
    }
    clap_host_posix_fd_support_t fds_{WatchFd, WatchFd, [](const clap_host_t* h, int fd) RGSDAW_LAMBDA_ABI {
                                          Self(h)->loop_.RemoveFd(fd);
                                          return true;
                                      }};
    clap_host_gui_t gui_{
        [](const clap_host_t*) RGSDAW_LAMBDA_ABI {},
        [](const clap_host_t* h, std::uint32_t w, std::uint32_t hgt) RGSDAW_LAMBDA_ABI {
            Self(h)->loop_.ResizeEditorWindow(static_cast<int>(w), static_cast<int>(hgt));
            return true;
        },
        [](const clap_host_t*) RGSDAW_LAMBDA_ABI { return true; },
        [](const clap_host_t*) RGSDAW_LAMBDA_ABI { return true; },
        [](const clap_host_t* h, bool) RGSDAW_LAMBDA_ABI {
            ClapInstance* self = Self(h);
            self->loop_.Post([self] {
                self->CloseEditor();
                if (self->onEditorClosed_) self->onEditorClosed_();
            });
        }};
    // request_flush: the plugin has parameter changes from its window to
    // hand over, which also means its settings changed. Our audio thread
    // processes continuously, so the changes arrive with the next block.
    clap_host_params_t hostParams_{[](const clap_host_t*, clap_param_rescan_flags) RGSDAW_LAMBDA_ABI {},
                               [](const clap_host_t*, clap_id, clap_param_clear_flags) RGSDAW_LAMBDA_ABI {},
                               [](const clap_host_t* h) RGSDAW_LAMBDA_ABI { Self(h)->MarkChanged(); }};
    clap_host_state_t state_{[](const clap_host_t* h) RGSDAW_LAMBDA_ABI { Self(h)->MarkChanged(); }};
    // Latency and tail changes are picked up by the host's poll (main.cpp).
    clap_host_tail_t tail_{[](const clap_host_t*) RGSDAW_LAMBDA_ABI {}};
    clap_host_latency_t latency_{[](const clap_host_t*) RGSDAW_LAMBDA_ABI {}};

    // This block's note events, handed to the plugin through inEvents_.
    union ClapEvent {
        clap_event_note_t note;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
    };
    std::array<ClapEvent, rgsdaw::audio::kMaxBlockEvents + rgsdaw::audio::kMaxBlockParamEvents> events_{};
    std::uint32_t eventCount_ = 0;
    std::uint16_t noteDialect_ = 0; // 0: no note input
    clap_input_events_t inEvents_{this,
                                  [](const clap_input_events_t* list) RGSDAW_LAMBDA_ABI -> std::uint32_t {
                                      return static_cast<const ClapInstance*>(list->ctx)->eventCount_;
                                  },
                                  [](const clap_input_events_t* list, std::uint32_t index) RGSDAW_LAMBDA_ABI -> const clap_event_header_t* {
                                      const auto* self = static_cast<const ClapInstance*>(list->ctx);
                                      return index < self->eventCount_ ? &self->events_[index].note.header : nullptr;
                                  }};
    // Parameter changes the plugin reports while processing (automation from
    // its own window) mean its settings changed.
    // It's also the "last tweaked" parameter.
    clap_output_events_t outEvents_{this, [](const clap_output_events_t* list, const clap_event_header_t* e) RGSDAW_LAMBDA_ABI {
                                        if (e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE) {
                                            auto* self = static_cast<ClapInstance*>(list->ctx);
                                            self->MarkChanged();
                                            const auto* pv = reinterpret_cast<const clap_event_param_value_t*>(e);
                                            const int index = self->IndexOf(pv->param_id);
                                            if (index >= 0) {
                                                self->MarkTouched(static_cast<std::uint32_t>(index),
                                                                  static_cast<float>(self->clapParams_[static_cast<std::size_t>(index)].Normalize(pv->value)));
                                            }
                                        }
                                        return true;
                                    }};
    std::vector<ClapParam> clapParams_;                              // automatable, in the DAW's order
    std::vector<std::pair<clap_id, std::uint32_t>> paramById_;   // sorted by id

    HostLoop& loop_;
    clap_host_t host_{};
    ClapLibrary library_;
    const clap_plugin_t* plugin_ = nullptr;
    std::string name_;
    std::uint32_t inputChannels_ = 2;
    std::vector<OutputInfo> outputs_;               // every output, main first (names as the plugin gives them)
    std::vector<std::uint32_t> portChannels_;       // each output port's real channel count
    std::vector<std::vector<float*>> portPtrs_;     // per port, its channel pointers for this block
    std::vector<clap_audio_buffer_t> outBuffers_;   // one per output port
    std::vector<float> scratch_;                    // outputs the DAW doesn't take
    std::uint32_t maxFrames_ = 0;
    bool active_ = false;
    bool floating_ = false;
    bool embedded_ = false;
    std::int64_t steadyTime_ = 0;
    std::atomic<std::thread::id> audioThread_{};
    clap_id nextTimer_ = 1;
    std::map<clap_id, HostLoop::TimerId> timerIds_;
};

} // namespace

std::unique_ptr<PluginInstance> CreateClapInstance(HostLoop& loop) { return std::make_unique<ClapInstance>(loop); }

void ScanClap(const std::string& path) {
    ClapLibrary library;
    std::string error;
    if (!library.Open(path, error)) {
        std::printf("%s\n", JoinFields({"error", error}).c_str());
        return;
    }
    const std::uint32_t count = library.factory->get_plugin_count(library.factory);
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* d = library.factory->get_plugin_descriptor(library.factory, i);
        if (d == nullptr || d->id == nullptr) continue;
        std::printf("%s\n", JoinFields({"plugin", d->id, d->name ? d->name : d->id, d->vendor ? d->vendor : "",
                                        d->version ? d->version : "", JoinFeatures(d->features)})
                                .c_str());
    }
}

} // namespace plughost
