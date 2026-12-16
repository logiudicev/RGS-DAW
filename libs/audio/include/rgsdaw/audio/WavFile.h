#pragma once
// WAV files for recorded takes: 32-bit float, mono or stereo, 44-byte header.
// The writer streams samples in and fixes the sizes in the header on Close,
// so a long recording never sits in memory. Never used on the audio thread.

#include "rgsdaw/audio/RenderGraph.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

namespace rgsdaw::audio {

class WavWriter {
public:
    WavWriter() = default;
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    bool Open(const std::filesystem::path& file, std::uint32_t sampleRate, std::uint32_t channels, std::string& error);
    // Interleaves and appends. right may be null for mono.
    bool Append(const float* left, const float* right, std::size_t frames);
    // Writes the final sizes into the header and closes. Safe to call twice.
    bool Close();
    std::uint64_t FramesWritten() const noexcept { return frames_; }

private:
    std::FILE* file_ = nullptr;
    std::uint32_t channels_ = 1;
    std::uint64_t frames_ = 0;
    std::uint32_t sampleRateForClose_ = 48000;
};

struct WavInfo {
    std::uint32_t sampleRate = 0;
    std::uint32_t channels = 0;
};

// Reads 16/24/32-bit integer or 32-bit float PCM WAV into a Clip (mono or
// stereo; extra channels are dropped). nullptr and an error message on failure.
std::shared_ptr<Clip> ReadWav(const std::filesystem::path& file, WavInfo& info, std::string& error);

} // namespace rgsdaw::audio
