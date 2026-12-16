// JACK backend. Loads libjack with dlopen and declares only the handful of
// functions it uses, so there is no build-time dependency on JACK headers.
// The function signatures follow the public JACK API (jack/jack.h).

#include "rgsdaw/audio/AudioDevice.h"

#include <atomic>
#include <cstring>

#if defined(__linux__) || defined(__APPLE__)
#    include <dlfcn.h>
#    define RGSDAW_HAVE_DLOPEN 1
#endif

namespace rgsdaw::audio {

#if RGSDAW_HAVE_DLOPEN

namespace {

// Opaque JACK types and the constants we need.
struct jack_client_t;
struct jack_port_t;
using jack_nframes_t = std::uint32_t;
using JackProcessCallback = int (*)(jack_nframes_t, void*);
using JackXRunCallback = int (*)(void*);
using JackShutdownCallback = void (*)(void*);
constexpr int kJackNullOption = 0x00;
constexpr int kJackNoStartServer = 0x01;
constexpr unsigned long kJackPortIsInput = 0x1;
constexpr unsigned long kJackPortIsOutput = 0x2;
constexpr unsigned long kJackPortIsPhysical = 0x4;
constexpr const char* kJackDefaultAudioType = "32 bit float mono audio";

struct JackApi {
    void* library = nullptr;
    jack_client_t* (*client_open)(const char*, int, int*, ...) = nullptr;
    int (*client_close)(jack_client_t*) = nullptr;
    jack_port_t* (*port_register)(jack_client_t*, const char*, const char*, unsigned long, unsigned long) = nullptr;
    void* (*port_get_buffer)(jack_port_t*, jack_nframes_t) = nullptr;
    const char* (*port_name)(const jack_port_t*) = nullptr;
    int (*set_process_callback)(jack_client_t*, JackProcessCallback, void*) = nullptr;
    int (*set_xrun_callback)(jack_client_t*, JackXRunCallback, void*) = nullptr;
    void (*on_shutdown)(jack_client_t*, JackShutdownCallback, void*) = nullptr;
    int (*activate)(jack_client_t*) = nullptr;
    int (*deactivate)(jack_client_t*) = nullptr;
    jack_nframes_t (*get_sample_rate)(jack_client_t*) = nullptr;
    jack_nframes_t (*get_buffer_size)(jack_client_t*) = nullptr;
    const char** (*get_ports)(jack_client_t*, const char*, const char*, unsigned long) = nullptr;
    int (*connect)(jack_client_t*, const char*, const char*) = nullptr;
    void (*free)(void*) = nullptr;

    template <typename Fn>
    bool Resolve(Fn& fn, const char* name) {
        fn = reinterpret_cast<Fn>(dlsym(library, name));
        return fn != nullptr;
    }

    bool Load(std::string& error) {
        library = dlopen("libjack.so.0", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            library = dlopen("libjack.0.dylib", RTLD_NOW | RTLD_LOCAL);
        }
        if (library == nullptr) {
            error = "JACK is not installed (libjack not found); install pipewire-jack or jack2";
            return false;
        }
        const bool ok = Resolve(client_open, "jack_client_open") && Resolve(client_close, "jack_client_close") &&
                        Resolve(port_register, "jack_port_register") &&
                        Resolve(port_get_buffer, "jack_port_get_buffer") && Resolve(port_name, "jack_port_name") &&
                        Resolve(set_process_callback, "jack_set_process_callback") &&
                        Resolve(set_xrun_callback, "jack_set_xrun_callback") &&
                        Resolve(on_shutdown, "jack_on_shutdown") && Resolve(activate, "jack_activate") &&
                        Resolve(deactivate, "jack_deactivate") && Resolve(get_sample_rate, "jack_get_sample_rate") &&
                        Resolve(get_buffer_size, "jack_get_buffer_size") && Resolve(get_ports, "jack_get_ports") &&
                        Resolve(connect, "jack_connect") && Resolve(free, "jack_free");
        if (!ok) {
            error = "libjack is missing expected functions";
        }
        return ok;
    }

    ~JackApi() {
        if (library != nullptr) {
            dlclose(library);
        }
    }
};

class JackDevice final : public AudioDevice {
public:
    explicit JackDevice(std::string clientName) : clientName_(std::move(clientName)) {}
    ~JackDevice() override { Stop(); }

    bool Start(Engine& engine, std::string& error) override {
        if (client_ != nullptr) {
            return true;
        }
        if (!api_.library && !api_.Load(error)) {
            return false;
        }
        int status = 0;
        client_ = api_.client_open(clientName_.c_str(), kJackNoStartServer | kJackNullOption, &status);
        if (client_ == nullptr) {
            error = "cannot connect to a JACK server (is PipeWire or jackd running?)";
            return false;
        }
        engine_ = &engine;
        left_ = api_.port_register(client_, "out_left", kJackDefaultAudioType, kJackPortIsOutput, 0);
        right_ = api_.port_register(client_, "out_right", kJackDefaultAudioType, kJackPortIsOutput, 0);
        if (left_ == nullptr || right_ == nullptr) {
            error = "cannot register JACK output ports";
            Stop();
            return false;
        }
        api_.set_process_callback(client_, &JackDevice::OnProcess, this);
        api_.set_xrun_callback(client_, &JackDevice::OnXrun, this);
        api_.on_shutdown(client_, &JackDevice::OnShutdown, this);
        sampleRate_ = api_.get_sample_rate(client_);
        blockFrames_ = api_.get_buffer_size(client_);
        if (api_.activate(client_) != 0) {
            error = "cannot activate the JACK client";
            Stop();
            return false;
        }
        ConnectToSpeakers();
        return true;
    }

    void Stop() override {
        if (client_ == nullptr) {
            return;
        }
        api_.deactivate(client_); // after this, OnProcess is never called again
        api_.client_close(client_);
        client_ = nullptr;
        engine_ = nullptr;
    }

    double SampleRate() const override { return static_cast<double>(sampleRate_); }
    std::uint32_t BlockFrames() const override { return blockFrames_; }
    std::uint64_t XrunCount() const override { return xruns_.load(std::memory_order_relaxed); }
    std::string Name() const override { return "JACK"; }

private:
    static int OnProcess(jack_nframes_t frames, void* self) {
        auto* device = static_cast<JackDevice*>(self);
        auto* left = static_cast<float*>(device->api_.port_get_buffer(device->left_, frames));
        auto* right = static_cast<float*>(device->api_.port_get_buffer(device->right_, frames));
        device->engine_->Process(left, right, frames);
        return 0;
    }

    static int OnXrun(void* self) {
        static_cast<JackDevice*>(self)->xruns_.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }

    static void OnShutdown(void* self) {
        // The server went away; the client handle is no longer usable.
        static_cast<JackDevice*>(self)->client_ = nullptr;
    }

    // Connects our outputs to the first two physical playback ports, if any.
    void ConnectToSpeakers() {
        const char** ports = api_.get_ports(client_, nullptr, kJackDefaultAudioType,
                                            kJackPortIsPhysical | kJackPortIsInput);
        if (ports == nullptr) {
            return;
        }
        if (ports[0] != nullptr) {
            api_.connect(client_, api_.port_name(left_), ports[0]);
            api_.connect(client_, api_.port_name(right_), ports[1] != nullptr ? ports[1] : ports[0]);
        }
        api_.free(static_cast<void*>(ports));
    }

    std::string clientName_;
    JackApi api_;
    jack_client_t* client_ = nullptr;
    jack_port_t* left_ = nullptr;
    jack_port_t* right_ = nullptr;
    Engine* engine_ = nullptr;
    jack_nframes_t sampleRate_ = 0;
    jack_nframes_t blockFrames_ = 0;
    std::atomic<std::uint64_t> xruns_{0};
};

} // namespace

std::unique_ptr<AudioDevice> CreateJackDevice(std::string clientName) {
    return std::make_unique<JackDevice>(std::move(clientName));
}

#else // no dlopen (Windows): JACK backend not available yet

namespace {
class UnavailableDevice final : public AudioDevice {
public:
    bool Start(Engine&, std::string& error) override {
        error = "JACK backend is not available on this platform yet";
        return false;
    }
    void Stop() override {}
    double SampleRate() const override { return 48000.0; }
    std::uint32_t BlockFrames() const override { return 0; }
    std::uint64_t XrunCount() const override { return 0; }
    std::string Name() const override { return "none"; }
};
} // namespace

std::unique_ptr<AudioDevice> CreateJackDevice(std::string) {
    return std::make_unique<UnavailableDevice>();
}

#endif

} // namespace rgsdaw::audio
