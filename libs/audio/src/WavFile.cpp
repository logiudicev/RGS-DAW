#include "rgsdaw/audio/WavFile.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace rgsdaw::audio {

namespace {

constexpr std::uint16_t kFormatPcm = 1;
constexpr std::uint16_t kFormatFloat = 3;
constexpr std::uint16_t kFormatExtensible = 0xFFFE;

void Put16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
}
void Put32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint16_t Get16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Get32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::array<std::uint8_t, 44> MakeHeader(std::uint32_t sampleRate, std::uint32_t channels, std::uint64_t frames) {
    std::array<std::uint8_t, 44> h{};
    const std::uint32_t blockAlign = channels * 4;
    const auto dataBytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(frames * blockAlign, 0xFFFFFFFFull - 36));
    std::memcpy(h.data(), "RIFF", 4);
    Put32(h.data() + 4, 36 + dataBytes);
    std::memcpy(h.data() + 8, "WAVEfmt ", 8);
    Put32(h.data() + 16, 16);
    Put16(h.data() + 20, kFormatFloat);
    Put16(h.data() + 22, static_cast<std::uint16_t>(channels));
    Put32(h.data() + 24, sampleRate);
    Put32(h.data() + 28, sampleRate * blockAlign);
    Put16(h.data() + 32, static_cast<std::uint16_t>(blockAlign));
    Put16(h.data() + 34, 32);
    std::memcpy(h.data() + 36, "data", 4);
    Put32(h.data() + 40, dataBytes);
    return h;
}

} // namespace

WavWriter::~WavWriter() { Close(); }

bool WavWriter::Open(const std::filesystem::path& path, std::uint32_t sampleRate, std::uint32_t channels,
                     std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    file_ = std::fopen(path.string().c_str(), "wb+");
    if (file_ == nullptr) {
        error = "cannot create " + path.string();
        return false;
    }
    channels_ = channels;
    frames_ = 0;
    const auto header = MakeHeader(sampleRate, channels, 0);
    // Sample rate is written again on Close along with the sizes.
    sampleRateForClose_ = sampleRate;
    return std::fwrite(header.data(), 1, header.size(), file_) == header.size();
}

bool WavWriter::Append(const float* left, const float* right, std::size_t frames) {
    if (file_ == nullptr) return false;
    if (channels_ == 1) {
        const bool ok = std::fwrite(left, sizeof(float), frames, file_) == frames;
        frames_ += frames;
        return ok;
    }
    float interleaved[2 * 1024];
    std::size_t done = 0;
    bool ok = true;
    while (done < frames) {
        const std::size_t n = std::min<std::size_t>(frames - done, 1024);
        for (std::size_t i = 0; i < n; ++i) {
            interleaved[2 * i] = left[done + i];
            interleaved[2 * i + 1] = right != nullptr ? right[done + i] : left[done + i];
        }
        ok = ok && std::fwrite(interleaved, sizeof(float), 2 * n, file_) == 2 * n;
        done += n;
    }
    frames_ += frames;
    return ok;
}

bool WavWriter::Close() {
    if (file_ == nullptr) return true;
    const auto header = MakeHeader(sampleRateForClose_, channels_, frames_);
    bool ok = std::fseek(file_, 0, SEEK_SET) == 0 && std::fwrite(header.data(), 1, header.size(), file_) == header.size();
    ok = std::fclose(file_) == 0 && ok;
    file_ = nullptr;
    return ok;
}

std::shared_ptr<Clip> ReadWav(const std::filesystem::path& path, WavInfo& info, std::string& error) {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) {
        error = "cannot open " + path.string();
        return nullptr;
    }
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[65536];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
    std::fclose(f);

    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        error = path.filename().string() + " is not a WAV file";
        return nullptr;
    }
    std::uint16_t format = 0;
    std::uint16_t bits = 0;
    const std::uint8_t* data = nullptr;
    std::size_t dataSize = 0;
    for (std::size_t pos = 12; pos + 8 <= bytes.size();) {
        const std::uint32_t size = Get32(bytes.data() + pos + 4);
        const std::uint8_t* body = bytes.data() + pos + 8;
        const std::size_t available = std::min<std::size_t>(size, bytes.size() - pos - 8);
        if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && available >= 16) {
            format = Get16(body);
            info.channels = Get16(body + 2);
            info.sampleRate = Get32(body + 4);
            bits = Get16(body + 14);
            if (format == kFormatExtensible && available >= 26) format = Get16(body + 24);
        } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
            data = body;
            dataSize = available;
        }
        pos += 8 + size + (size & 1u);
    }
    const bool supported = info.channels >= 1 && ((format == kFormatFloat && bits == 32) ||
                                                  (format == kFormatPcm && (bits == 16 || bits == 24 || bits == 32)));
    if (data == nullptr || !supported) {
        error = path.filename().string() + ": unsupported WAV format";
        return nullptr;
    }
    const std::size_t bytesPerSample = bits / 8u;
    const std::size_t frames = dataSize / (bytesPerSample * info.channels);
    auto clip = std::make_shared<Clip>();
    clip->left.resize(frames);
    if (info.channels > 1) clip->right.resize(frames);
    auto sample = [&](std::size_t frame, std::size_t channel) -> float {
        const std::uint8_t* p = data + (frame * info.channels + channel) * bytesPerSample;
        if (format == kFormatFloat) {
            float v;
            std::memcpy(&v, p, 4);
            return v;
        }
        if (bits == 16) return static_cast<float>(static_cast<std::int16_t>(Get16(p))) / 32768.0f;
        if (bits == 24) {
            const auto v = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) << 8 | static_cast<std::uint32_t>(p[1]) << 16 |
                                                     static_cast<std::uint32_t>(p[2]) << 24) >> 8;
            return static_cast<float>(v) / 8388608.0f;
        }
        return static_cast<float>(static_cast<std::int32_t>(Get32(p))) / 2147483648.0f;
    };
    for (std::size_t i = 0; i < frames; ++i) {
        clip->left[i] = sample(i, 0);
        if (info.channels > 1) clip->right[i] = sample(i, 1);
    }
    return clip;
}

} // namespace rgsdaw::audio
