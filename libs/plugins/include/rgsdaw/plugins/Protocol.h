#pragma once
// Control messages between the DAW and a plugin host process: one message per
// line, fields separated by tabs, over an ipc::Stream (a socket on Linux and
// macOS, pipes on Windows). Never used on the audio thread. Messages:
//
//   DAW -> host   load <path> <plugin id> <sample rate> <max frames> [<state>]
//                     (state: base64, restored before "ok" so the first
//                     block already uses it)
//                 editor          (show the plugin window)
//                 state get       (ask for the plugin's saved settings)
//                 state set <state>
//   host -> DAW   outputs <name> <channels> ...    (before "ok")
//                 param <index> <id> <name> <default> <value> <steps>
//                     (before "ok", one per automatable parameter; values
//                     normalized 0..1; steps 0 = continuous)
//                 ok <plugin name> <latency frames> <tail>
//                     (tail: frames, 4294967294 unknown, 4294967295 endless)
//                 latency <latency frames> <tail>   (either changed)
//                 error <message>
//                 editor shown | editor closed
//                 state data <state> | state loaded | state error <message>
//                 changed         (the plugin's settings changed, e.g. a
//                                  knob turned in its window)
//                 touched <index> <value>  (a parameter moved in its window:
//                                  the "last tweaked" one)
//
// Scanner output (plughost --scan <file>, on stdout):
//                 plugin <id> <name> <vendor> <version> <features, comma separated>
//                 done

#include "rgsdaw/plugins/Ipc.h"

#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::plugins {

std::vector<std::string> SplitFields(std::string_view line);
std::string JoinFields(const std::vector<std::string>& fields); // tabs and newlines in fields become spaces

// Buffered line reader over a stream (which it doesn't own).
class LineReader {
public:
    explicit LineReader(ipc::Stream& stream) : stream_(stream) {}
    // Waits up to timeoutMs (-1 forever) for a full line. Returns false on
    // timeout, error or end of stream.
    bool ReadLine(std::string& line, int timeoutMs);
    // Returns a full line if one is already buffered or readable right now.
    bool TryReadLine(std::string& line);
    // True once the other end closed the stream (as opposed to a timeout).
    bool Eof() const noexcept { return eof_; }

private:
    bool TakeBufferedLine(std::string& line);
    ipc::Stream& stream_;
    std::string buffer_;
    std::size_t scanned_ = 0; // bytes of buffer_ already searched for '\n'
    bool eof_ = false;
};

bool WriteLine(ipc::Stream& stream, const std::string& line);

// Plugin state travels as base64 so it fits in one line. Decode returns false
// on characters outside the alphabet or a bad length.
std::string EncodeBase64(std::string_view bytes);
bool DecodeBase64(std::string_view text, std::string& bytes);

} // namespace rgsdaw::plugins
