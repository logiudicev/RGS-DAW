// ALSA backend: the fallback when no PipeWire or JACK server is running.
// Talks to the hardware through libasound (loaded with dlopen, so there is no
// build-time dependency). Uses the "plughw" layer so ALSA converts sample
// format and channel count: we always read 2 inputs (1 and 2) and write 2
// outputs, whatever the card's native layout (the M4 has 4 of each).

#include "rgsdaw/audio/AudioDevice.h"

#if defined(__linux__)

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>

namespace rgsdaw::audio {

namespace {

struct snd_pcm_t;
using snd_pcm_uframes_t = unsigned long;
using snd_pcm_sframes_t = long;
constexpr int kStreamPlayback = 0;
constexpr int kStreamCapture = 1;
constexpr int kFormatFloatLE = 14;      // SND_PCM_FORMAT_FLOAT_LE
constexpr int kAccessRwInterleaved = 3; // SND_PCM_ACCESS_RW_INTERLEAVED
constexpr unsigned kRate = 48000;
constexpr unsigned kLatencyUs = 10667;  // about 512 frames of buffer (4 periods of ~128) at 48 kHz
constexpr unsigned kChannels = 2;

struct AlsaApi {
    void* library = nullptr;
    int (*pcm_open)(snd_pcm_t**, const char*, int, int) = nullptr;
    int (*pcm_set_params)(snd_pcm_t*, int, int, unsigned, unsigned, int, unsigned) = nullptr;
    int (*pcm_get_params)(snd_pcm_t*, snd_pcm_uframes_t*, snd_pcm_uframes_t*) = nullptr;
    snd_pcm_sframes_t (*pcm_readi)(snd_pcm_t*, void*, snd_pcm_uframes_t) = nullptr;
    snd_pcm_sframes_t (*pcm_writei)(snd_pcm_t*, const void*, snd_pcm_uframes_t) = nullptr;
    int (*pcm_recover)(snd_pcm_t*, int, int) = nullptr;
    int (*pcm_close)(snd_pcm_t*) = nullptr;
    int (*card_next)(int*) = nullptr;
    int (*card_get_name)(int, char**) = nullptr;
    const char* (*strerror)(int) = nullptr;

    template <typename Fn>
    bool Resolve(Fn& fn, const char* name) {
        fn = reinterpret_cast<Fn>(dlsym(library, name));
        return fn != nullptr;
    }

    bool Load(std::string& error) {
        if (library != nullptr) return true;
        library = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            error = "libasound not found";
            return false;
        }
        const bool ok = Resolve(pcm_open, "snd_pcm_open") && Resolve(pcm_set_params, "snd_pcm_set_params") &&
                        Resolve(pcm_get_params, "snd_pcm_get_params") && Resolve(pcm_readi, "snd_pcm_readi") &&
                        Resolve(pcm_writei, "snd_pcm_writei") && Resolve(pcm_recover, "snd_pcm_recover") &&
                        Resolve(pcm_close, "snd_pcm_close") && Resolve(card_next, "snd_card_next") &&
                        Resolve(card_get_name, "snd_card_get_name") && Resolve(strerror, "snd_strerror");
        if (!ok) error = "libasound is missing expected functions";
        return ok;
    }

    ~AlsaApi() {
        if (library != nullptr) dlclose(library);
    }
};

class AlsaDevice final : public AudioDevice {
public:
    explicit AlsaDevice(std::string deviceOverride) : override_(std::move(deviceOverride)) {}
    ~AlsaDevice() override { Stop(); }

    bool Start(Engine& engine, std::string& error) override {
        if (running_.load()) return true;
        if (!api_.Load(error)) return false;
        engine_ = &engine;
        std::string device = override_;
        if (device.empty()) {
            const auto devices = ListInputDevices();
            const int preferred = PreferredInputDevice(devices);
            device = preferred >= 0 && IsM4Name(devices[static_cast<std::size_t>(preferred)].name)
                ? devices[static_cast<std::size_t>(preferred)].id
                : "default";
        }
        return Open(device, error);
    }

    void Stop() override {
        if (!running_.exchange(false)) return;
        if (thread_.joinable()) thread_.join();
        if (capture_ != nullptr) api_.pcm_close(capture_);
        if (playback_ != nullptr) api_.pcm_close(playback_);
        capture_ = playback_ = nullptr;
    }

    double SampleRate() const override { return kRate; }
    std::uint32_t BlockFrames() const override { return period_; }
    std::uint64_t XrunCount() const override { return xruns_.load(); }
    std::string Name() const override { return "ALSA"; }

    std::vector<InputDevice> ListInputDevices() override {
        std::vector<InputDevice> devices;
        std::string ignored;
        if (!api_.Load(ignored)) return devices;
        int card = -1;
        while (api_.card_next(&card) == 0 && card >= 0) {
            char* name = nullptr;
            if (api_.card_get_name(card, &name) == 0 && name != nullptr) {
                devices.push_back({"plughw:" + std::to_string(card), name, kChannels});
                std::free(name);
            }
        }
        return devices;
    }

    bool SelectInputDevice(const std::string& id, std::string& error) override {
        if (engine_ == nullptr) {
            error = "audio is not running";
            return false;
        }
        Stop();
        return Open(id, error);
    }

    std::string SelectedInputDevice() const override {
        std::lock_guard lock(mutex_);
        return device_;
    }
    std::uint32_t InputChannels() const override { return running_.load() ? kChannels : 0; }

    // One capture period to read a block, plus the playback buffer we keep
    // filled (two periods of lead). An estimate: ALSA doesn't report the
    // converter and USB delays of the hardware.
    std::uint32_t RoundTripLatencyFrames() const override { return running_.load() ? period_ * 3 : 0; }

private:
    bool Open(const std::string& device, std::string& error) {
        auto fail = [&](const char* what, int err) {
            error = std::string(what) + " " + device + ": " + api_.strerror(err);
            if (capture_ != nullptr) api_.pcm_close(capture_);
            if (playback_ != nullptr) api_.pcm_close(playback_);
            capture_ = playback_ = nullptr;
            return false;
        };
        int err = api_.pcm_open(&capture_, device.c_str(), kStreamCapture, 0);
        if (err < 0) return fail("cannot open capture on", err);
        err = api_.pcm_open(&playback_, device.c_str(), kStreamPlayback, 0);
        if (err < 0) return fail("cannot open playback on", err);
        err = api_.pcm_set_params(capture_, kFormatFloatLE, kAccessRwInterleaved, kChannels, kRate, 1, kLatencyUs);
        if (err < 0) return fail("cannot configure capture on", err);
        err = api_.pcm_set_params(playback_, kFormatFloatLE, kAccessRwInterleaved, kChannels, kRate, 1, kLatencyUs);
        if (err < 0) return fail("cannot configure playback on", err);
        snd_pcm_uframes_t buffer = 0;
        snd_pcm_uframes_t period = 0;
        api_.pcm_get_params(capture_, &buffer, &period);
        period_ = static_cast<std::uint32_t>(period > 0 ? period : 256);
        {
            std::lock_guard lock(mutex_);
            device_ = device;
        }
        running_.store(true);
        thread_ = std::thread([this] { Loop(); });
        return true;
    }

    void Loop() {
        // Ask for real-time priority; fine if not allowed (needs the audio group or rtkit).
        sched_param param{};
        param.sched_priority = 70;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);

        const std::size_t n = period_;
        std::vector<float> interleavedIn(n * kChannels, 0.0f);
        std::vector<float> interleavedOut(n * kChannels, 0.0f);
        std::vector<float> in0(n), in1(n), outL(n), outR(n);
        const float* inputs[2] = {in0.data(), in1.data()};

        // Two periods of silence in the playback buffer before we start.
        api_.pcm_writei(playback_, interleavedOut.data(), n);
        api_.pcm_writei(playback_, interleavedOut.data(), n);

        while (running_.load()) {
            snd_pcm_sframes_t got = api_.pcm_readi(capture_, interleavedIn.data(), n);
            if (got < 0) {
                xruns_.fetch_add(1);
                api_.pcm_recover(capture_, static_cast<int>(got), 1);
                continue;
            }
            const auto frames = static_cast<std::uint32_t>(got);
            for (std::uint32_t i = 0; i < frames; ++i) {
                in0[i] = interleavedIn[i * kChannels];
                in1[i] = interleavedIn[i * kChannels + 1];
            }
            engine_->Process(inputs, kChannels, outL.data(), outR.data(), frames);
            for (std::uint32_t i = 0; i < frames; ++i) {
                interleavedOut[i * kChannels] = outL[i];
                interleavedOut[i * kChannels + 1] = outR[i];
            }
            const snd_pcm_sframes_t put = api_.pcm_writei(playback_, interleavedOut.data(), frames);
            if (put < 0) {
                xruns_.fetch_add(1);
                api_.pcm_recover(playback_, static_cast<int>(put), 1);
            }
        }
    }

    std::string override_;
    AlsaApi api_;
    Engine* engine_ = nullptr;
    snd_pcm_t* capture_ = nullptr;
    snd_pcm_t* playback_ = nullptr;
    std::uint32_t period_ = 256;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> xruns_{0};
    mutable std::mutex mutex_;
    std::string device_;
};

} // namespace

std::unique_ptr<AudioDevice> CreateAlsaDevice(std::string deviceOverride) {
    return std::make_unique<AlsaDevice>(std::move(deviceOverride));
}

} // namespace rgsdaw::audio

#elif defined(__APPLE__)

namespace rgsdaw::audio {
namespace {
class NoAlsa final : public AudioDevice {
public:
    bool Start(Engine&, std::string& error) override {
        error = "ALSA is Linux only";
        return false;
    }
    void Stop() override {}
    double SampleRate() const override { return 48000.0; }
    std::uint32_t BlockFrames() const override { return 0; }
    std::uint64_t XrunCount() const override { return 0; }
    std::string Name() const override { return "none"; }
    std::vector<InputDevice> ListInputDevices() override { return {}; }
    bool SelectInputDevice(const std::string&, std::string& error) override {
        error = "ALSA is Linux only";
        return false;
    }
    std::string SelectedInputDevice() const override { return {}; }
    std::uint32_t InputChannels() const override { return 0; }
    std::uint32_t RoundTripLatencyFrames() const override { return 0; }
};
} // namespace
std::unique_ptr<AudioDevice> CreateAlsaDevice(std::string) { return std::make_unique<NoAlsa>(); }
} // namespace rgsdaw::audio

#endif
