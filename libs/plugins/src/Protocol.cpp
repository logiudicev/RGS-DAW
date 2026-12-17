#include "rgsdaw/plugins/Protocol.h"
#include "rgsdaw/plugins/SharedAudio.h"

#include <cerrno>
#include <cstdint>
#include <climits>

#if defined(__has_feature)
#    if __has_feature(realtime_sanitizer)
#        include <sanitizer/rtsan_interface.h>
#        define RGSDAW_RTSAN_ACTIVE 1
#    endif
#endif

#include <linux/futex.h>
#include <poll.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace rgsdaw::plugins {

// --- Futexes -----------------------------------------------------------------

void FutexWake(std::atomic<std::uint32_t>& word) noexcept {
    // FUTEX_WAKE never blocks: it wakes any sleeper on the word and returns,
    // with no allocation, lock or I/O, which is why real-time code uses it to
    // signal other threads and processes. RealtimeSanitizer flags every raw
    // syscall(), so this one call is exempted on purpose. It is the only RTSan
    // exemption in the code base (docs/PERFORMANCE-BUDGETS.md).
#if RGSDAW_RTSAN_ACTIVE
    __rtsan_disable();
#endif
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
#if RGSDAW_RTSAN_ACTIVE
    __rtsan_enable();
#endif
}

void FutexWait(std::atomic<std::uint32_t>& word, std::uint32_t expected, int timeoutMs) noexcept {
    timespec timeout{timeoutMs / 1000, static_cast<long>(timeoutMs % 1000) * 1000000L};
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAIT, expected, &timeout, nullptr, 0);
}

// --- Lines -------------------------------------------------------------------

std::vector<std::string> SplitFields(std::string_view line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        fields.emplace_back(line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return fields;
}

std::string JoinFields(const std::vector<std::string>& fields) {
    std::string line;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i > 0) line += '\t';
        for (const char c : fields[i]) {
            line += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
        }
    }
    return line;
}

bool LineReader::TakeBufferedLine(std::string& line) {
    // Plugin states can make lines megabytes long, so search only the bytes
    // that arrived since the last look.
    const std::size_t newline = buffer_.find('\n', scanned_);
    if (newline == std::string::npos) {
        scanned_ = buffer_.size();
        return false;
    }
    line = buffer_.substr(0, newline);
    buffer_.erase(0, newline + 1);
    scanned_ = 0;
    return true;
}

bool LineReader::ReadLine(std::string& line, int timeoutMs) {
    while (!TakeBufferedLine(line)) {
        pollfd pfd{fd_, POLLIN, 0};
        const int ready = poll(&pfd, 1, timeoutMs);
        if (ready <= 0) {
            if (ready < 0 && errno == EINTR) continue;
            return false;
        }
        char chunk[65536];
        const ssize_t n = read(fd_, chunk, sizeof(chunk));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            eof_ = (n == 0);
            return false;
        }
        buffer_.append(chunk, static_cast<std::size_t>(n));
    }
    return true;
}

bool LineReader::TryReadLine(std::string& line) {
    return TakeBufferedLine(line) || ReadLine(line, 0);
}

bool WriteLine(int fd, const std::string& line) {
    const std::string data = line + "\n";
    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = write(fd, data.data() + sent, data.size() - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

// --- Base64 ------------------------------------------------------------------

namespace {
constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int Base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
} // namespace

std::string EncodeBase64(std::string_view bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 3 <= bytes.size(); i += 3) {
        const std::uint32_t v = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                                (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8) |
                                static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 2]));
        out += kBase64[(v >> 18) & 63];
        out += kBase64[(v >> 12) & 63];
        out += kBase64[(v >> 6) & 63];
        out += kBase64[v & 63];
    }
    const std::size_t rest = bytes.size() - i;
    if (rest > 0) {
        std::uint32_t v = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16;
        if (rest == 2) v |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8;
        out += kBase64[(v >> 18) & 63];
        out += kBase64[(v >> 12) & 63];
        out += rest == 2 ? kBase64[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

bool DecodeBase64(std::string_view text, std::string& bytes) {
    bytes.clear();
    if (text.size() % 4 != 0) return false;
    bytes.reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const bool last = i + 4 == text.size();
        int pad = 0;
        if (last && text[i + 3] == '=') pad = text[i + 2] == '=' ? 2 : 1;
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = text[i + k];
            int d = 0;
            if (c == '=' && k >= static_cast<std::size_t>(4 - pad)) {
                d = 0;
            } else {
                d = Base64Value(c);
                if (d < 0) return false;
            }
            v = (v << 6) | static_cast<std::uint32_t>(d);
        }
        bytes += static_cast<char>((v >> 16) & 0xFF);
        if (pad < 2) bytes += static_cast<char>((v >> 8) & 0xFF);
        if (pad < 1) bytes += static_cast<char>(v & 0xFF);
    }
    return true;
}

} // namespace rgsdaw::plugins
