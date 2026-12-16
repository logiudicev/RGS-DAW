#pragma once
// Loading and saving the manifest of a song folder on disk.
// Never call these from the audio thread: they read and write files.

#include "rgsdaw/songfile/ManifestParser.h"
#include "rgsdaw/songfile/SongManifest.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::songfile {

inline constexpr std::string_view kManifestFileName = "song.json";

// Reads <songFolder>/song.json. Errors from reading the file have an empty path.
ParseResult LoadSongFolder(const std::filesystem::path& songFolder);

struct SaveResult {
    std::vector<ParseError> errors; // validation problems or the I/O failure
    bool Ok() const noexcept { return errors.empty(); }
};

// Validates, then writes <songFolder>/song.json atomically: the text goes to a
// temporary file in the same folder, which is renamed over the old manifest.
// A crash mid-save leaves the old manifest intact. Creates the folder if needed.
SaveResult SaveSongFolder(const std::filesystem::path& songFolder, const SongManifest& manifest);

// Stem files the manifest names that don't exist in the folder, as relative paths.
std::vector<std::string> FindMissingStemFiles(const std::filesystem::path& songFolder,
                                              const SongManifest& manifest);

} // namespace rgsdaw::songfile
