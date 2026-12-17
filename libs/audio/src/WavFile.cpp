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

bool ReadWavLayout(const std::filesystem::path& path, WavLayout& layout, std::string& error) {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) {
        error = "cannot open " + path.string();
        return false;
    }
    std::uint8_t head[12];
    if (std::fread(head, 1, 12, f) != 12 || std::memcmp(head, "RIFF", 4) != 0 || std::memcmp(head + 8, "WAVE", 4) != 0) {
        std::fclose(f);
        error = path.filename().string() + " is not a WAV file";
        return false;
    }
    std::error_code ec;
    const auto fileSize = static_cast<std::uint64_t>(std::filesystem::file_size(path, ec));
    layout = WavLayout{};
    bool haveFmt = false;
    bool haveData = false;
    std::uint64_t dataSize = 0;
    std::uint64_t pos = 12;
    while (pos + 8 <= fileSize && !(haveFmt && haveData)) {
        std::uint8_t ch[8];
        if (std::fseek(f, static_cast<long>(pos), SEEK_SET) != 0 || std::fread(ch, 1, 8, f) != 8) break;
        const std::uint32_t size = Get32(ch + 4);
        if (std::memcmp(ch, "fmt ", 4) == 0 && size >= 16) {
            std::uint8_t body[40] = {};
            const std::size_t want = std::min<std::size_t>(size, sizeof(body));
            if (std::fread(body, 1, want, f) != want) break;
            layout.format = Get16(body);
            layout.channels = Get16(body + 2);
            layout.sampleRate = Get32(body + 4);
            layout.bits = Get16(body + 14);
            if (layout.format == kFormatExtensible && want >= 26) layout.format = Get16(body + 24);
            haveFmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            layout.dataOffset = pos + 8;
            // A recording cut short leaves the size unset (0 or 0xFFFFFFFF): use what's there.
            const std::uint64_t present = fileSize - layout.dataOffset;
            dataSize = (size == 0 || size == 0xFFFFFFFFu) ? present : std::min<std::uint64_t>(size, present);
            haveData = true;
        }
        pos += 8 + static_cast<std::uint64_t>(size) + (size & 1u);
    }
    std::fclose(f);
    const bool supported = layout.channels >= 1 &&
                           ((layout.format == kFormatFloat && layout.bits == 32) ||
                            (layout.format == kFormatPcm && (layout.bits == 16 || layout.bits == 24 || layout.bits == 32)));
    if (!haveData || !haveFmt || !supported) {
        error = path.filename().string() + ": unsupported WAV format";
        return false;
    }
    layout.frames = dataSize / layout.BytesPerFrame();
    return true;
}

void DecodeWavFrames(const WavLayout& layout, const std::uint8_t* raw, std::size_t frames, float* left, float* right) {
    const std::size_t bytesPerSample = layout.bits / 8u;
    auto sample = [&](std::size_t frame, std::size_t channel) -> float {
        const std::uint8_t* p = raw + (frame * layout.channels + channel) * bytesPerSample;
        if (layout.format == kFormatFloat) {
            float v;
            std::memcpy(&v, p, 4);
            return v;
        }
        if (layout.bits == 16) return static_cast<float>(static_cast<std::int16_t>(Get16(p))) / 32768.0f;
        if (layout.bits == 24) {
            const auto v = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) << 8 | static_cast<std::uint32_t>(p[1]) << 16 |
                                                     static_cast<std::uint32_t>(p[2]) << 24) >> 8;
            return static_cast<float>(v) / 8388608.0f;
        }
        return static_cast<float>(static_cast<std::int32_t>(Get32(p))) / 2147483648.0f;
    };
    const bool stereo = layout.channels > 1;
    for (std::size_t i = 0; i < frames; ++i) {
        left[i] = sample(i, 0);
        if (right != nullptr) right[i] = stereo ? sample(i, 1) : left[i];
    }
}

std::shared_ptr<Clip> ReadWav(const std::filesystem::path& path, WavInfo& info, std::string& error) {
    WavLayout layout;
    if (!ReadWavLayout(path, layout, error)) return nullptr;
    info.sampleRate = layout.sampleRate;
    info.channels = layout.channels;
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) {
        error = "cannot open " + path.string();
        return nullptr;
    }
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(layout.frames) * layout.BytesPerFrame());
    const bool ok = std::fseek(f, static_cast<long>(layout.dataOffset), SEEK_SET) == 0 &&
                    std::fread(raw.data(), 1, raw.size(), f) == raw.size();
    std::fclose(f);
    if (!ok) {
        error = "cannot read " + path.string();
        return nullptr;
    }
    auto clip = std::make_shared<Clip>();
    clip->left.resize(static_cast<std::size_t>(layout.frames));
    if (layout.channels > 1) clip->right.resize(static_cast<std::size_t>(layout.frames));
    DecodeWavFrames(layout, raw.data(), static_cast<std::size_t>(layout.frames), clip->left.data(),
                    layout.channels > 1 ? clip->right.data() : nullptr);
    return clip;
}

} // namespace rgsdaw::audio
