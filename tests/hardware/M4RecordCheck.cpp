// Hardware check with a real MOTU M4. Run on the machine the M4 is plugged
// into, with a microphone on input 1:
//
//     RGSDAW_HARDWARE_TESTS=1 ctest --preset linux-debug -L hardware --output-on-failure
//   or run build/<preset>/tests/hardware_m4_record directly.
//
// What it does:
//   1. Opens audio the way the DAW does (PipeWire/JACK, else ALSA) and finds the M4.
//   2. Shows input 1's level for 2 seconds (talk into the mic).
//   3. Records 3 seconds from input 1 onto a mono track (keep talking).
//   4. Checks the take has signal, then plays it back through the M4 for
//      3 seconds - you should hear it in the middle, on both sides - and
//      checks the playback is identical on left and right.
//
// Skips (exit 77) unless RGSDAW_HARDWARE_TESTS=1, or if no M4 is found.

#include "rgsdaw/audio/AudioDevice.h"
#include "rgsdaw/audio/Recorder.h"
#include "rgsdaw/audio/WavFile.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

using namespace rgsdaw::audio;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

std::unique_ptr<RenderGraph> MonoTrack(double rate, bool armed, bool monitor, std::shared_ptr<RecordStream> stream,
                                       std::shared_ptr<const Clip> take) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = rate;
    g->maxBlockFrames = 4096;
    TrackNode t;
    t.id = 1;
    t.source = SourceKind::Input;
    t.inputLeft = 0; // input 1
    t.armed = armed;
    t.monitor = monitor;
    t.record = std::move(stream);
    t.take = std::move(take);
    g->tracks.push_back(t);
    g->Prepare();
    return g;
}

double ToDb(float level) { return level > 0.0f ? 20.0 * std::log10(static_cast<double>(level)) : -120.0; }

int failures = 0;
void Expect(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

} // namespace

int main() {
    if (std::getenv("RGSDAW_HARDWARE_TESTS") == nullptr) {
        std::printf("SKIP: set RGSDAW_HARDWARE_TESTS=1 to run the M4 hardware check\n");
        return 77;
    }
    Engine engine;
    std::string error;
    auto device = OpenBestDevice(engine, "rgsdaw-m4-check", error);
    if (!device) {
        std::printf("SKIP: no audio: %s\n", error.c_str());
        return 77;
    }
    std::printf("Audio: %s, %.0f Hz, %u frames per block\n", device->Name().c_str(), device->SampleRate(),
                device->BlockFrames());
    std::printf("Input devices:\n");
    const auto devices = device->ListInputDevices();
    for (const InputDevice& d : devices) {
        std::printf("  %s  (%u inputs)%s\n", d.name.c_str(), d.channels, IsM4Name(d.name) || IsM4Name(d.id) ? "  <- M4" : "");
    }
    const int m4 = PreferredInputDevice(devices);
    if (m4 < 0 || !(IsM4Name(devices[static_cast<std::size_t>(m4)].name) || IsM4Name(devices[static_cast<std::size_t>(m4)].id))) {
        std::printf("SKIP: no M4 found among the input devices above\n");
        return 77;
    }
    if (!device->SelectInputDevice(devices[static_cast<std::size_t>(m4)].id, error)) {
        std::printf("FAIL: cannot select the M4: %s\n", error.c_str());
        return 1;
    }
    Expect(device->InputChannels() >= 1, "M4 inputs connected (" + std::to_string(device->InputChannels()) + ")");
    const double rate = device->SampleRate();

    std::printf("\nTalk into the mic on INPUT 1 now. Level for 2 seconds:\n");
    engine.SetGraph(MonoTrack(rate, false, false, nullptr, nullptr));
    float levelPeak = 0.0f;
    for (int i = 0; i < 10; ++i) {
        std::this_thread::sleep_for(200ms);
        const float p = engine.ReadInputPeak(0);
        levelPeak = std::max(levelPeak, p);
        std::printf("  input 1: %6.1f dBFS\n", ToDb(p));
    }
    Expect(levelPeak > 0.01f, "input 1 has signal before recording (peak " + std::to_string(ToDb(levelPeak)) + " dBFS)");

    std::printf("\nRecording 3 seconds from input 1 - keep talking...\n");
    const fs::path file = fs::temp_directory_path() / "rgsdaw-m4-check.wav";
    Recorder recorder;
    const std::uint32_t latency = device->RoundTripLatencyFrames();
    std::printf("round-trip latency (compensated): %u frames, %.1f ms\n", latency, 1000.0 * latency / rate);
    if (!recorder.Start({{1, file, 1}}, static_cast<std::uint32_t>(rate), error, latency)) {
        std::printf("FAIL: %s\n", error.c_str());
        return 1;
    }
    engine.SetGraph(MonoTrack(rate, true, false, recorder.StreamFor(1), nullptr));
    std::this_thread::sleep_for(100ms);
    engine.Record();
    std::this_thread::sleep_for(3s);
    engine.Stop();
    const auto takes = recorder.Stop();
    Expect(!takes.empty() && takes[0].droppedFrames == 0, "take written with no dropped samples");

    WavInfo info;
    auto clip = ReadWav(file, info, error);
    if (!clip) {
        std::printf("FAIL: %s\n", error.c_str());
        return 1;
    }
    float takePeak = 0.0f;
    for (const float s : clip->left) takePeak = std::max(takePeak, std::fabs(s));
    const double seconds = static_cast<double>(clip->Frames()) / rate;
    Expect(info.channels == 1, "mono track recorded one channel");
    Expect(seconds > 2.8 && seconds < 3.3, "take is about 3 seconds (" + std::to_string(seconds) + " s)");
    Expect(takePeak > 0.01f, "take has signal (peak " + std::to_string(ToDb(takePeak)) + " dBFS)");

    std::printf("\nPlaying the take back through the M4 - it should sound centred, on both sides.\n");
    engine.SetGraph(MonoTrack(rate, false, false, nullptr, clip));
    std::this_thread::sleep_for(100ms);
    engine.Play();
    float outL = 0.0f;
    float outR = 0.0f;
    for (int i = 0; i < 15; ++i) {
        std::this_thread::sleep_for(200ms);
        const MeterReading m = engine.ReadMeter();
        outL = std::max(outL, m.peakLeft);
        outR = std::max(outR, m.peakRight);
    }
    engine.Stop();
    device->Stop();
    std::printf("playback peaks: left %.1f dBFS, right %.1f dBFS\n", ToDb(outL), ToDb(outR));
    Expect(std::fabs(outL - outR) < 1e-6f && outL > 0.0f, "playback is the same on left and right (centred)");

    // Sample-exact check of the same playback, offline.
    Engine offline;
    offline.SetGraph(MonoTrack(rate, false, false, nullptr, clip));
    offline.Play();
    std::vector<float> l(512), r(512);
    bool identical = true;
    for (std::size_t done = 0; done < clip->Frames(); done += 512) {
        offline.Process(l.data(), r.data(), 512);
        for (std::size_t i = 0; i < 512; ++i) identical = identical && l[i] == r[i];
    }
    Expect(identical, "every playback sample is identical on left and right");
    std::printf("\nTake kept at %s\n%s\n", file.c_str(), failures == 0 ? "ALL PASS" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
