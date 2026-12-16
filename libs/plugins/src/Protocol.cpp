#include "rgsdaw/plugins/Protocol.h"
#include "rgsdaw/plugins/SharedAudio.h"

#include <cerrno>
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
    const std::size_t newline = buffer_.find('\n');
    if (newline == std::string::npos) {
        return false;
    }
    line = buffer_.substr(0, newline);
    buffer_.erase(0, newline + 1);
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
        char chunk[4096];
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

} // namespace rgsdaw::plugins
