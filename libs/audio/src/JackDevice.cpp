// JACK backend. Loads libjack with dlopen and declares only the handful of
// functions it uses, so there is no build-time dependency on JACK headers.
// The function signatures follow the public JACK API (jack/jack.h).
// On PipeWire systems libjack is PipeWire's own (pipewire-jack), so this
// client runs directly in PipeWire's graph.

#include "rgsdaw/audio/AudioDevice.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>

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
struct jack_latency_range_t {
    jack_nframes_t min;
    jack_nframes_t max;
};
constexpr int kJackCaptureLatency = 0;
constexpr int kJackPlaybackLatency = 1;
constexpr int kJackNullOption = 0x00;
constexpr int kJackNoStartServer = 0x01;
constexpr unsigned long kJackPortIsInput = 0x1;
constexpr unsigned long kJackPortIsOutput = 0x2;
constexpr unsigned long kJackPortIsPhysical = 0x4;
constexpr const char* kJackDefaultAudioType = "32 bit float mono audio";
constexpr const char* kJackDefaultMidiType = "8 bit raw midi";
struct jack_midi_event_t {
    jack_nframes_t time;
    std::size_t size;
    unsigned char* buffer;
};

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
    int (*port_disconnect)(jack_client_t*, jack_port_t*) = nullptr;
    void (*port_get_latency_range)(jack_port_t*, int, jack_latency_range_t*) = nullptr;
    void (*free)(void*) = nullptr;
    // MIDI (optional: without them there's no MIDI input).
    std::uint32_t (*midi_get_event_count)(void*) = nullptr;
    int (*midi_event_get)(jack_midi_event_t*, void*, std::uint32_t) = nullptr;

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
            error = "libjack not found (install pipewire-jack or jack2)";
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
                        Resolve(connect, "jack_connect") && Resolve(port_disconnect, "jack_port_disconnect") &&
                        Resolve(port_get_latency_range, "jack_port_get_latency_range") &&
                        Resolve(free, "jack_free");
        if (!ok) {
            error = "libjack is missing expected functions";
        }
        if (ok && !(Resolve(midi_get_event_count, "jack_midi_get_event_count") && Resolve(midi_event_get, "jack_midi_event_get"))) {
            midi_get_event_count = nullptr; // audio still works; there's just no MIDI input
            midi_event_get = nullptr;
        }
        return ok;
    }

    ~JackApi() {
        if (library != nullptr) {
            dlclose(library);
        }
    }
};

// libjack from PipeWire links libpipewire; if it's mapped, we're on PipeWire.
bool RunningOnPipeWire() {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        if (line.find("libpipewire") != std::string::npos) return true;
    }
    return false;
}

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
            error = "no PipeWire or JACK server to connect to";
            return false;
        }
        engine_ = &engine;
        onPipeWire_ = RunningOnPipeWire();
        left_ = api_.port_register(client_, "out_left", kJackDefaultAudioType, kJackPortIsOutput, 0);
        right_ = api_.port_register(client_, "out_right", kJackDefaultAudioType, kJackPortIsOutput, 0);
        // All input ports exist from the start; choosing a device only changes
        // connections, so the audio thread never sees the port list change.
        for (std::uint32_t i = 0; i < kMaxInputChannels; ++i) {
            const std::string name = "in_" + std::to_string(i + 1);
            inputs_[i] = api_.port_register(client_, name.c_str(), kJackDefaultAudioType, kJackPortIsInput, 0);
        }
        if (api_.midi_event_get != nullptr) midiIn_ = api_.port_register(client_, "midi_in", kJackDefaultMidiType, kJackPortIsInput, 0);
        if (left_ == nullptr || right_ == nullptr || inputs_[0] == nullptr) {
            error = "cannot register JACK ports";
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
        ConnectMidiInputs();
        // A keyboard plugged in later gets connected within two seconds, even
        // while the app is idle and not drawing.
        if (midiIn_ != nullptr) {
            midiWatchStop_ = false;
            midiWatcher_ = std::thread([this] {
                std::unique_lock lock(watchMutex_);
                while (!watchWake_.wait_for(lock, std::chrono::seconds(2), [this] { return midiWatchStop_; })) {
                    lock.unlock();
                    MidiInputs();
                    lock.lock();
                }
            });
        }
        // Default input: an M4 if connected, otherwise the first capture device.
        const auto devices = ListInputDevices();
        if (const int preferred = PreferredInputDevice(devices); preferred >= 0) {
            std::string ignored;
            SelectInputDevice(devices[static_cast<std::size_t>(preferred)].id, ignored);
        }
        return true;
    }

    void Stop() override {
        if (client_ == nullptr) {
            return;
        }
        if (midiWatcher_.joinable()) {
            {
                std::lock_guard lock(watchMutex_);
                midiWatchStop_ = true;
            }
            watchWake_.notify_all();
            midiWatcher_.join();
        }
        api_.deactivate(client_); // after this, OnProcess is never called again
        api_.client_close(client_);
        client_ = nullptr;
        engine_ = nullptr;
    }

    double SampleRate() const override { return static_cast<double>(sampleRate_); }
    std::uint32_t BlockFrames() const override { return blockFrames_; }
    std::uint64_t XrunCount() const override { return xruns_.load(std::memory_order_relaxed); }
    std::string Name() const override { return onPipeWire_ ? "PipeWire (JACK API)" : "JACK"; }

    std::vector<InputDevice> ListInputDevices() override {
        std::vector<InputDevice> devices;
        if (client_ == nullptr) return devices;
        // Hardware capture ports are physical *output* ports in JACK terms.
        const char** ports = api_.get_ports(client_, nullptr, kJackDefaultAudioType, kJackPortIsPhysical | kJackPortIsOutput);
        if (ports == nullptr) return devices;
        for (int i = 0; ports[i] != nullptr; ++i) {
            const std::string port = ports[i];
            const std::string client = port.substr(0, port.find(':'));
            auto it = std::find_if(devices.begin(), devices.end(), [&](const InputDevice& d) { return d.id == client; });
            if (it == devices.end()) {
                devices.push_back({client, client, 0});
                it = devices.end() - 1;
            }
            ++it->channels;
        }
        api_.free(static_cast<void*>(ports));
        return devices;
    }

    bool SelectInputDevice(const std::string& id, std::string& error) override {
        if (client_ == nullptr) {
            error = "audio is not running";
            return false;
        }
        const char** ports = api_.get_ports(client_, nullptr, kJackDefaultAudioType, kJackPortIsPhysical | kJackPortIsOutput);
        std::vector<std::string> devicePorts;
        for (int i = 0; ports != nullptr && ports[i] != nullptr; ++i) {
            const std::string port = ports[i];
            if (port.substr(0, port.find(':')) == id) devicePorts.push_back(port);
        }
        if (ports != nullptr) api_.free(static_cast<void*>(ports));
        if (devicePorts.empty()) {
            error = "input device " + id + " not found";
            return false;
        }
        for (jack_port_t* in : inputs_) {
            if (in != nullptr) api_.port_disconnect(client_, in);
        }
        const std::uint32_t count = std::min<std::uint32_t>(static_cast<std::uint32_t>(devicePorts.size()), kMaxInputChannels);
        for (std::uint32_t i = 0; i < count; ++i) {
            api_.connect(client_, devicePorts[i].c_str(), api_.port_name(inputs_[i]));
        }
        {
            std::lock_guard lock(selectionMutex_);
            selected_ = id;
        }
        inputCount_.store(count, std::memory_order_release);
        return true;
    }

    std::vector<std::string> MidiInputs() override {
        std::lock_guard lock(midiMutex_);
        std::vector<std::string> out = PhysicalMidiPorts();
        // New ones get connected (connecting one that already is does nothing).
        for (const std::string& port : out) {
            if (std::find(connectedMidi_.begin(), connectedMidi_.end(), port) == connectedMidi_.end()) {
                api_.connect(client_, port.c_str(), api_.port_name(midiIn_));
            }
        }
        connectedMidi_ = out;
        return out;
    }

private:
    std::vector<std::string> PhysicalMidiPorts() {
        std::vector<std::string> out;
        if (client_ == nullptr || midiIn_ == nullptr) return out;
        const char** ports = api_.get_ports(client_, nullptr, kJackDefaultMidiType, kJackPortIsPhysical | kJackPortIsOutput);
        for (int i = 0; ports != nullptr && ports[i] != nullptr; ++i) out.emplace_back(ports[i]);
        if (ports != nullptr) api_.free(static_cast<void*>(ports));
        return out;
    }

    // Every MIDI keyboard or controller plays (FL Studio turns them all on too).
    void ConnectMidiInputs() { MidiInputs(); }

public:

    std::string SelectedInputDevice() const override {
        std::lock_guard lock(selectionMutex_);
        return selected_;
    }
    std::uint32_t InputChannels() const override { return inputCount_.load(std::memory_order_acquire); }

    // JACK reports the latency of the hardware connected to our ports:
    // capture latency on our input, playback latency on our output.
    std::uint32_t RoundTripLatencyFrames() const override {
        if (client_ == nullptr) return 0;
        jack_latency_range_t capture{0, 0};
        jack_latency_range_t playback{0, 0};
        api_.port_get_latency_range(inputs_[0], kJackCaptureLatency, &capture);
        api_.port_get_latency_range(left_, kJackPlaybackLatency, &playback);
        return capture.max + playback.max;
    }

private:
    static int OnProcess(jack_nframes_t frames, void* self) {
        auto* device = static_cast<JackDevice*>(self);
        auto* left = static_cast<float*>(device->api_.port_get_buffer(device->left_, frames));
        auto* right = static_cast<float*>(device->api_.port_get_buffer(device->right_, frames));
        // All registered input ports have buffers; unconnected ones read as silence.
        // We hand the engine every port, so a channel that is selected but not
        // connected reads as silence rather than missing.
        std::array<const float*, kMaxInputChannels> in{};
        const std::uint32_t count = device->inputCount_.load(std::memory_order_acquire);
        for (std::uint32_t i = 0; i < kMaxInputChannels; ++i) {
            in[i] = static_cast<const float*>(device->api_.port_get_buffer(device->inputs_[i], frames));
        }
        // MIDI first: keys pressed in this period play in it.
        if (device->midiIn_ != nullptr) {
            void* midi = device->api_.port_get_buffer(device->midiIn_, frames);
            const std::uint32_t events = midi != nullptr ? device->api_.midi_get_event_count(midi) : 0;
            for (std::uint32_t i = 0; i < events; ++i) {
                jack_midi_event_t e{};
                if (device->api_.midi_event_get(&e, midi, i) != 0 || e.size < 3) continue;
                const unsigned char status = e.buffer[0] & 0xF0;
                const std::uint8_t key = e.buffer[1] & 0x7F;
                const std::uint8_t vel = e.buffer[2] & 0x7F;
                if (status == 0x90 && vel > 0) {
                    device->engine_->MidiNote(key, static_cast<float>(vel) / 127.0f, true, e.time);
                } else if (status == 0x80 || (status == 0x90 && vel == 0)) {
                    device->engine_->MidiNote(key, 0.0f, false, e.time);
                }
            }
        }
        device->engine_->Process(in.data(), std::max<std::uint32_t>(count, 2), left, right, frames);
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
    jack_port_t* midiIn_ = nullptr; // MIDI from every keyboard (when libjack has MIDI)
    std::vector<std::string> connectedMidi_;
    std::mutex midiMutex_; // MidiInputs runs on the UI thread and the watcher
    std::thread midiWatcher_;
    std::mutex watchMutex_;
    std::condition_variable watchWake_;
    bool midiWatchStop_ = false;
    jack_port_t* right_ = nullptr;
    std::array<jack_port_t*, kMaxInputChannels> inputs_{};
    std::atomic<std::uint32_t> inputCount_{0};
    mutable std::mutex selectionMutex_; // UI thread only
    std::string selected_;
    Engine* engine_ = nullptr;
    jack_nframes_t sampleRate_ = 0;
    jack_nframes_t blockFrames_ = 0;
    bool onPipeWire_ = false;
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
        error = "not available on this platform yet";
        return false;
    }
    void Stop() override {}
    double SampleRate() const override { return 48000.0; }
    std::uint32_t BlockFrames() const override { return 0; }
    std::uint64_t XrunCount() const override { return 0; }
    std::string Name() const override { return "none"; }
    std::vector<InputDevice> ListInputDevices() override { return {}; }
    bool SelectInputDevice(const std::string&, std::string& error) override {
        error = "no audio backend";
        return false;
    }
    std::string SelectedInputDevice() const override { return {}; }
    std::uint32_t InputChannels() const override { return 0; }
    std::uint32_t RoundTripLatencyFrames() const override { return 0; }
};
} // namespace

std::unique_ptr<AudioDevice> CreateJackDevice(std::string) {
    return std::make_unique<UnavailableDevice>();
}
std::unique_ptr<AudioDevice> CreateAlsaDevice(std::string) {
    return std::make_unique<UnavailableDevice>();
}

#endif

} // namespace rgsdaw::audio
