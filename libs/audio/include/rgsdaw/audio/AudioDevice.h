#pragma once
// Audio devices: stereo output plus up to kMaxInputChannels inputs.
// Backends call the engine from their audio thread.
//
// Backends, in the order OpenBestDevice tries them:
//   Linux:   1. JACK API: on PipeWire systems this is PipeWire's own JACK
//               interface (pipewire-jack), which runs us directly in
//               PipeWire's graph; on JACK systems it is jack2.
//            2. ALSA: direct to the hardware, when no PipeWire or JACK server runs.
//   Windows: WASAPI (shared, event-driven), MIDI through WinMM.
//   macOS:   CoreAudio, MIDI through CoreMIDI; JACK if CoreAudio fails.

#include "rgsdaw/audio/Engine.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::audio {

struct InputDevice {
    std::string id;     // backend-specific: JACK client name, ALSA device string
    std::string name;   // for display
    std::uint32_t channels = 0;
};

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

    // Inputs. Listing and selecting happen on the UI thread while running.
    virtual std::vector<InputDevice> ListInputDevices() = 0;
    virtual bool SelectInputDevice(const std::string& id, std::string& error) = 0;
    virtual std::string SelectedInputDevice() const = 0;
    virtual std::uint32_t InputChannels() const = 0;

    // Input latency + output latency, in frames: how late a performance
    // arrives compared to the playback the performer heard. Recordings are
    // moved earlier by this much so they line up.
    virtual std::uint32_t RoundTripLatencyFrames() const = 0;

    // MIDI keyboards and controllers playing into the DAW (their port names);
    // empty when the backend has no MIDI input. Also connects any that were
    // plugged in since the last call, so a keyboard can come and go.
    virtual std::vector<std::string> MidiInputs() { return {}; }
};

// True for names that identify a MOTU M4 ("M4", "MOTU M4", "M4 Pro", ALSA
// card id "M4"), case-insensitive, without matching words that merely
// contain "m4" (e.g. "SM48").
bool IsM4Name(std::string_view name);

// Picks the input device to use by default: an M4 if one is connected,
// otherwise the first device. -1 if the list is empty.
int PreferredInputDevice(const std::vector<InputDevice>& devices);

std::unique_ptr<AudioDevice> CreateJackDevice(std::string clientName);
#if defined(_WIN32)
std::unique_ptr<AudioDevice> CreateWasapiDevice();
#endif
#if defined(__APPLE__)
std::unique_ptr<AudioDevice> CreateCoreAudioDevice();
#endif
// deviceOverride: ALSA device string to use instead of auto-detection
// (e.g. "null" in tests). Empty means: an M4 if present, else "default".
std::unique_ptr<AudioDevice> CreateAlsaDevice(std::string deviceOverride = {});

// Tries JACK (PipeWire or jack2), then ALSA. Returns a started device, or
// nullptr with every backend's error joined in `error`.
std::unique_ptr<AudioDevice> OpenBestDevice(Engine& engine, const std::string& clientName, std::string& error);

} // namespace rgsdaw::audio
