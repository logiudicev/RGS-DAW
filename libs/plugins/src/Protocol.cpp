#include "rgsdaw/plugins/Protocol.h"

#include <cstdint>

namespace rgsdaw::plugins {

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
    // A Windows text-mode writer ends lines with "\r\n"; the protocol never uses '\r'.
    const std::size_t end = newline > 0 && buffer_[newline - 1] == '\r' ? newline - 1 : newline;
    line = buffer_.substr(0, end);
    buffer_.erase(0, newline + 1);
    scanned_ = 0;
    return true;
}

bool LineReader::ReadLine(std::string& line, int timeoutMs) {
    while (!TakeBufferedLine(line)) {
        char chunk[65536];
        const long n = stream_.Read(chunk, sizeof(chunk), timeoutMs);
        if (n == 0) return false; // timed out
        if (n < 0) {
            eof_ = true;
            return false;
        }
        buffer_.append(chunk, static_cast<std::size_t>(n));
    }
    return true;
}

bool LineReader::TryReadLine(std::string& line) {
    return TakeBufferedLine(line) || ReadLine(line, 0);
}

bool WriteLine(ipc::Stream& stream, const std::string& line) {
    const std::string data = line + "\n";
    return stream.Write(data.data(), data.size());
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
