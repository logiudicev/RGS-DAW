#include "rgsdaw/audio/AudioDevice.h"

#include <cctype>
#include <cstdlib>

namespace rgsdaw::audio {

bool IsM4Name(std::string_view name) {
    std::string lower;
    lower.reserve(name.size());
    for (const char c : name) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("motu") != std::string::npos && lower.find("m4") != std::string::npos) {
        return true;
    }
    // "m4" as a whole word: not preceded or followed by a letter or digit.
    for (std::size_t at = lower.find("m4"); at != std::string::npos; at = lower.find("m4", at + 1)) {
        const bool startOk = at == 0 || !std::isalnum(static_cast<unsigned char>(lower[at - 1]));
        const bool endOk = at + 2 >= lower.size() || !std::isalnum(static_cast<unsigned char>(lower[at + 2]));
        if (startOk && endOk) return true;
    }
    return false;
}

int PreferredInputDevice(const std::vector<InputDevice>& devices) {
    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (IsM4Name(devices[i].name) || IsM4Name(devices[i].id)) return static_cast<int>(i);
    }
    return devices.empty() ? -1 : 0;
}

std::unique_ptr<AudioDevice> OpenBestDevice(Engine& engine, const std::string& clientName, std::string& error) {
#if defined(_WIN32)
    (void)clientName;
    auto wasapi = CreateWasapiDevice();
    if (wasapi->Start(engine, error)) return wasapi;
    error = "WASAPI: " + error;
    return nullptr;
#else
#if defined(__APPLE__)
    std::string coreError;
    auto core = CreateCoreAudioDevice();
    if (core->Start(engine, coreError)) return core;
#endif
    std::string jackError;
    auto jack = CreateJackDevice(clientName);
    if (jack->Start(engine, jackError)) {
        return jack;
    }
    std::string alsaError;
    const char* forced = std::getenv("RGSDAW_ALSA_DEVICE");
    auto alsa = CreateAlsaDevice(forced != nullptr ? forced : "");
    if (alsa->Start(engine, alsaError)) {
        return alsa;
    }
#if defined(__APPLE__)
    error = "CoreAudio: " + coreError + "; JACK: " + jackError;
    (void)alsaError;
#else
    error = "JACK/PipeWire: " + jackError + "; ALSA: " + alsaError;
#endif
    return nullptr;
#endif
}

} // namespace rgsdaw::audio
