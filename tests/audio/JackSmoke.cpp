// JACK check: plays a tone through a real JACK server for 2 seconds.
// Exits 77 (CTest "skipped") if no JACK server is reachable.
// CI starts `jackd -d dummy` before the tests so this runs there.

#include "rgsdaw/audio/AudioDevice.h"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace rgsdaw::audio;

int main() {
    auto device = CreateJackDevice("rgsdaw-jack-smoke");
    Engine engine;
    std::string error;
    if (!device->Start(engine, error)) {
        std::printf("SKIP: %s\n", error.c_str());
        return 77;
    }
    std::printf("JACK: %.0f Hz, %u frames per block\n", device->SampleRate(), device->BlockFrames());

    auto graph = std::make_unique<RenderGraph>();
    graph->sampleRate = device->SampleRate();
    graph->maxBlockFrames = 1024;
    TrackNode tone;
    tone.id = 1;
    tone.toneHz = 440.0f;
    graph->tracks.push_back(tone);
    graph->Prepare();
    engine.SetGraph(std::move(graph));
    engine.Play();

    float peak = 0.0f;
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        engine.CollectGarbage();
        const MeterReading m = engine.ReadMeter();
        peak = m.peakLeft > peak ? m.peakLeft : peak;
    }
    const auto blocks = engine.BlocksProcessed();
    const auto xruns = device->XrunCount();
    device->Stop();

    const double expectedBlocks = 2.0 * device->SampleRate() / device->BlockFrames();
    std::printf("blocks: %llu (expected about %.0f), xruns: %llu, peak: %.3f\n",
                static_cast<unsigned long long>(blocks), expectedBlocks,
                static_cast<unsigned long long>(xruns), static_cast<double>(peak));
    // The tone (level 0.2) is a mono source, centred: each speaker gets 0.2 * 0.7071.
    const bool ok = static_cast<double>(blocks) > expectedBlocks * 0.8 && peak > 0.135f && peak < 0.147f;
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
