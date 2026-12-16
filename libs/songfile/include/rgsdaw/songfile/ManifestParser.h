#pragma once
// Reads song.json text into a SongManifest and validates it.
// Never throws. Collects every problem it finds, not just the first.

#include "rgsdaw/songfile/SongManifest.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::songfile {

struct ParseError {
    std::string path;    // JSON pointer to the problem, e.g. "/sections/2/tempoBpm"
    std::string message; // plain-language description
};

struct ParseResult {
    std::optional<SongManifest> manifest; // set only when errors is empty
    std::vector<ParseError> errors;

    bool Ok() const noexcept { return manifest.has_value(); }
};

ParseResult ParseManifest(std::string_view jsonText);

// Kebab-case check shared by every ID and tag: "verse-a", "titans-main-theme".
bool IsValidId(std::string_view text) noexcept;

// A stem path must stay inside the song folder: relative, forward slashes,
// no "." or ".." segments, no empty segments, no drive letters or backslashes.
bool IsValidSongRelativePath(std::string_view path) noexcept;

} // namespace rgsdaw::songfile
