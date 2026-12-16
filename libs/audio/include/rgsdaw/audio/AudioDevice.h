#pragma once
// An audio output device. Backends call the engine from their audio thread.

#include "rgsdaw/audio/Engine.h"

#include <cstdint>
#include <memory>
#include <string>

namespace rgsdaw::audio {

class AudioDevice {
public:
    virtual ~AudioDevice() = default;

    // Starts calling engine.Process from the device's audio thread.
    virtual bool Start(Engine& engine, std::string& error) = 0;
    // Stops; after this returns, Process is never called again.
    virtual void Stop() = 0;

    virtual double SampleRate() const = 0;
    virtual std::uint32_t BlockFrames() const = 0;
    virtual std::uint64_t XrunCount() const = 0;
    virtual std::string Name() const = 0;
};

// JACK client (works with PipeWire's JACK layer and real JACK). libjack is
// loaded at runtime, so RGS-DAW builds and starts without JACK installed;
// Start reports a clear error instead.
std::unique_ptr<AudioDevice> CreateJackDevice(std::string clientName);

} // namespace rgsdaw::audio
