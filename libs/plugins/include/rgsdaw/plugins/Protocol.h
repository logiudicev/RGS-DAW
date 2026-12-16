#pragma once
// Control messages between the DAW and a plugin host process: one message per
// line, fields separated by tabs, over a Unix socket. Never used on the audio
// thread. Messages:
//
//   DAW -> host   load <path> <plugin id> <sample rate> <max frames>
//                 editor          (show the plugin window)
//   host -> DAW   ok <plugin name>
//                 error <message>
//                 editor shown | editor closed
//
// Scanner output (plughost --scan <file>, on stdout):
//                 plugin <id> <name> <vendor> <version> <features, comma separated>
//                 done

#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::plugins {

std::vector<std::string> SplitFields(std::string_view line);
std::string JoinFields(const std::vector<std::string>& fields); // tabs and newlines in fields become spaces

// Buffered line reader over a file descriptor.
class LineReader {
public:
    explicit LineReader(int fd) : fd_(fd) {}
    // Waits up to timeoutMs (-1 forever) for a full line. Returns false on
    // timeout, error or end of stream.
    bool ReadLine(std::string& line, int timeoutMs);
    // Returns a full line if one is already buffered or readable right now.
    bool TryReadLine(std::string& line);
    int Fd() const noexcept { return fd_; }
    // True once the other end closed the stream (as opposed to a timeout).
    bool Eof() const noexcept { return eof_; }

private:
    bool TakeBufferedLine(std::string& line);
    int fd_;
    std::string buffer_;
    bool eof_ = false;
};

bool WriteLine(int fd, const std::string& line);

} // namespace rgsdaw::plugins
