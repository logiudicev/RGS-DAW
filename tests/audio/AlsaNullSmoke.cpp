// ALSA fallback check without hardware: runs the ALSA backend against ALSA's
// built-in "null" device (reads silence, discards output) and checks the
// duplex loop calls the engine at the expected rate with inputs present.
// Exits 77 (skipped) if libasound or the null device is unavailable.

#include "rgsdaw/audio/AudioDevice.h"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace rgsdaw::audio;

int main() {
    Engine engine;
    auto device = CreateAlsaDevice("null");
    std::string error;
    if (!device->Start(engine, error)) {
        std::printf("SKIP: %s\n", error.c_str());
        return 77;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const auto blocks = engine.BlocksProcessed();
    const auto inputs = engine.InputChannelsSeen();
    const auto period = device->BlockFrames();
    device->Stop();
    std::printf("ALSA null: %u frames per block, %llu blocks in 0.5 s, %u inputs, selected %s\n", period,
                static_cast<unsigned long long>(blocks), inputs, device->SelectedInputDevice().c_str());
    const bool ok = blocks > 10 && inputs == 2 && device->Name() == "ALSA";
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
