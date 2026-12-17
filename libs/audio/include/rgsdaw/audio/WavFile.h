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

// Where a WAV file's samples are and how they're stored: read from the header
// alone, so a long take can be streamed (TakeStream.h) instead of loaded.
struct WavLayout {
    std::uint32_t sampleRate = 0;
    std::uint32_t channels = 0;      // in the file
    std::uint16_t format = 0;        // 1 PCM, 3 float
    std::uint16_t bits = 0;          // 16, 24, 32
    std::uint64_t dataOffset = 0;    // byte offset of the first sample
    std::uint64_t frames = 0;
    std::uint32_t BytesPerFrame() const { return channels * (bits / 8u); }
};
bool ReadWavLayout(const std::filesystem::path& file, WavLayout& layout, std::string& error);

// Converts `frames` frames of the file's interleaved samples to float.
// right may be null (mono out); channels past the second are dropped.
void DecodeWavFrames(const WavLayout& layout, const std::uint8_t* raw, std::size_t frames, float* left, float* right);

// Reads 16/24/32-bit integer or 32-bit float PCM WAV into a Clip (mono or
// stereo; extra channels are dropped). nullptr and an error message on failure.
std::shared_ptr<Clip> ReadWav(const std::filesystem::path& file, WavInfo& info, std::string& error);

} // namespace rgsdaw::audio
