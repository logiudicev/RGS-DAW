// Records through a real JACK server: a helper JACK client plays a 440 Hz
// tone into RGS-DAW's input 1 (standing in for a microphone), a mono track
// armed on input 1 records it to a WAV file, and the take must play back
// centred (identical on both speakers). Exits 77 (skipped) without JACK.

#include "rgsdaw/audio/AudioDevice.h"
#include "rgsdaw/audio/Recorder.h"
#include "rgsdaw/audio/WavFile.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>

#include <dlfcn.h>

using namespace rgsdaw::audio;
namespace fs = std::filesystem;

namespace {

// Minimal JACK client that outputs a sine on one port.
struct ToneClient {
    void* lib = nullptr;
    void* client = nullptr;
    void* port = nullptr;
    double phase = 0.0;
    double rate = 48000.0;
    void* (*client_open)(const char*, int, int*, ...) = nullptr;
    int (*client_close)(void*) = nullptr;
    void* (*port_register)(void*, const char*, const char*, unsigned long, unsigned long) = nullptr;
    void* (*port_get_buffer)(void*, std::uint32_t) = nullptr;
    int (*set_process)(void*, int (*)(std::uint32_t, void*), void*) = nullptr;
    int (*activate)(void*) = nullptr;
    int (*connect)(void*, const char*, const char*) = nullptr;
    std::uint32_t (*sample_rate)(void*) = nullptr;

    bool Start(const char* target) {
        lib = dlopen("libjack.so.0", RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) return false;
        client_open = reinterpret_cast<decltype(client_open)>(dlsym(lib, "jack_client_open"));
        client_close = reinterpret_cast<decltype(client_close)>(dlsym(lib, "jack_client_close"));
        port_register = reinterpret_cast<decltype(port_register)>(dlsym(lib, "jack_port_register"));
        port_get_buffer = reinterpret_cast<decltype(port_get_buffer)>(dlsym(lib, "jack_port_get_buffer"));
        set_process = reinterpret_cast<decltype(set_process)>(dlsym(lib, "jack_set_process_callback"));
        activate = reinterpret_cast<decltype(activate)>(dlsym(lib, "jack_activate"));
        connect = reinterpret_cast<decltype(connect)>(dlsym(lib, "jack_connect"));
        sample_rate = reinterpret_cast<decltype(sample_rate)>(dlsym(lib, "jack_get_sample_rate"));
        int status = 0;
        client = client_open("rgsdaw-test-tone", 0x01, &status);
        if (client == nullptr) return false;
        rate = sample_rate(client);
        port = port_register(client, "out", "32 bit float mono audio", 0x2, 0);
        set_process(client, [](std::uint32_t frames, void* self) {
            auto* t = static_cast<ToneClient*>(self);
            auto* out = static_cast<float*>(t->port_get_buffer(t->port, frames));
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i] = 0.5f * static_cast<float>(std::sin(t->phase));
                t->phase += 2.0 * 3.141592653589793 * 440.0 / t->rate;
            }
            return 0;
        }, this);
        activate(client);
        return connect(client, "rgsdaw-test-tone:out", target) == 0;
    }
    ~ToneClient() {
        if (client) client_close(client);
        if (lib) dlclose(lib);
    }
};

std::unique_ptr<RenderGraph> MonoInputGraph(double rate, bool armed, std::shared_ptr<RecordStream> stream,
                                            std::shared_ptr<const Clip> take) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = rate;
    g->maxBlockFrames = 2048;
    TrackNode t;
    t.id = 1;
    t.source = SourceKind::Input;
    t.stereo = false;
    t.inputLeft = 0; // input 1
    t.monitor = false;
    t.armed = armed;
    t.record = std::move(stream);
    t.take = std::move(take);
    g->tracks.push_back(t);
    g->Prepare();
    return g;
}

int failures = 0;
void Expect(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

} // namespace

int main() {
    Engine engine;
    auto device = CreateJackDevice("rgsdaw-rec-test");
    std::string error;
    if (!device->Start(engine, error)) {
        std::printf("SKIP: %s\n", error.c_str());
        return 77;
    }
    ToneClient tone;
    if (!tone.Start("rgsdaw-rec-test:in_1")) {
        std::printf("SKIP: cannot start the helper tone client\n");
        return 77;
    }
    const double rate = device->SampleRate();
    std::printf("%s, %.0f Hz, %u frames; input device %s with %u channel(s); round-trip latency %u frames\n",
                device->Name().c_str(), rate, device->BlockFrames(), device->SelectedInputDevice().c_str(),
                device->InputChannels(), device->RoundTripLatencyFrames());

    // Input meter before recording.
    engine.SetGraph(MonoInputGraph(rate, false, nullptr, nullptr));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    engine.ReadInputPeak(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const float inputPeak = engine.ReadInputPeak(0);
    std::printf("input 1 peak before recording: %.3f\n", static_cast<double>(inputPeak));
    Expect(std::fabs(inputPeak - 0.5f) < 0.02f, "input meter shows the signal on input 1 before recording");

    // Record one second.
    const fs::path file = fs::temp_directory_path() / "rgsdaw-jack-record-test.wav";
    Recorder recorder;
    if (!recorder.Start({{1, file, 1}}, static_cast<std::uint32_t>(rate), error)) {
        std::printf("FAIL: %s\n", error.c_str());
        return 1;
    }
    engine.SetGraph(MonoInputGraph(rate, true, recorder.StreamFor(1), nullptr));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    engine.CollectGarbage();
    engine.Record();
    std::this_thread::sleep_for(std::chrono::seconds(1));
    engine.Stop();
    const auto takes = recorder.Stop();
    engine.SetGraph(MonoInputGraph(rate, false, nullptr, nullptr));
    device->Stop();
    engine.CollectGarbage();

    Expect(takes.size() == 1 && takes[0].droppedFrames == 0, "take written with no dropped samples");
    WavInfo info;
    auto clip = ReadWav(file, info, error);
    Expect(clip != nullptr, "take reads back from disk");
    if (!clip) return 1;
    const double seconds = static_cast<double>(clip->Frames()) / rate;
    float peak = 0.0f;
    int crossings = 0;
    for (std::size_t i = 1; i < clip->Frames(); ++i) {
        peak = std::max(peak, std::fabs(clip->left[i]));
        if (clip->left[i - 1] < 0.0f && clip->left[i] >= 0.0f) ++crossings;
    }
    std::printf("take: %.2f s, %u channel(s), peak %.3f, %.0f Hz\n", seconds, info.channels,
                static_cast<double>(peak), crossings / seconds);
    Expect(info.channels == 1, "mono track records one channel");
    Expect(seconds > 0.9 && seconds < 1.2, "take is about one second long");
    Expect(std::fabs(peak - 0.5f) < 0.02f, "take has the input's level");
    Expect(std::fabs(crossings / seconds - 440.0) < 5.0, "take has the input's pitch (440 Hz)");

    // Play the take back (offline) and check it's centred.
    Engine playback;
    playback.SetGraph(MonoInputGraph(rate, false, nullptr, clip));
    playback.Play();
    std::vector<float> l(512), r(512);
    bool centred = true;
    float outPeak = 0.0f;
    for (std::size_t done = 0; done < clip->Frames(); done += 512) {
        playback.Process(l.data(), r.data(), 512);
        for (std::size_t i = 0; i < 512; ++i) {
            centred = centred && l[i] == r[i];
            outPeak = std::max(outPeak, std::fabs(l[i]));
        }
    }
    Expect(centred, "playback is identical on left and right (centred)");
    Expect(std::fabs(outPeak - peak * 0.7071f) < 0.01f, "playback is at -3 dB per speaker (constant-power centre)");
    fs::remove(file);
    std::printf("%s\n", failures == 0 ? "ALL PASS" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
