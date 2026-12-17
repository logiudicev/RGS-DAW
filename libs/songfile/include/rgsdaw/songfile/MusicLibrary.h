#pragma once
// The music folder: every song folder under <music>/songs/, and an index of
// them in <music>/library.json, so the engine finds a song by its ID (level
// data and linked sections refer to songs by ID) without opening every
// manifest. The index is rebuilt from the manifests, never edited by hand:
// the manifests stay the truth, and a stale or missing index is rebuilt.
//
//   <music>/library.json
//   <music>/songs/<song-id>/song.json
//
// library.json:
//   { "schemaVersion": 1,
//     "songs": [ { "id": "titans-main-theme", "title": "Titans Main Theme",
//                  "folder": "songs/titans-main-theme",
//                  "sections": ["verse", "chorus"] } ] }
//
// Scanning also checks the folder: unreadable manifests, duplicate IDs,
// links to songs or sections that don't exist, and links whose tempo or key
// doesn't match the section they sit next to.

#include "rgsdaw/songfile/SongManifest.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::songfile {

inline constexpr std::string_view kLibraryFileName = "library.json";
inline constexpr std::string_view kSongsFolderName = "songs";
inline constexpr int kLibrarySchemaVersion = 1;

struct LibraryEntry {
    SongId id;
    std::string title;
    std::string folder; // relative to the music folder, forward slashes
    std::vector<SectionId> sections;
    bool operator==(const LibraryEntry&) const = default;
};

struct MusicLibrary {
    int schemaVersion = kLibrarySchemaVersion;
    std::vector<LibraryEntry> songs; // sorted by id
    bool operator==(const MusicLibrary&) const = default;
    const LibraryEntry* Find(std::string_view songId) const;
};

struct LibraryProblem {
    enum class Kind {
        UnreadableManifest, // a song folder whose song.json doesn't load
        DuplicateId,        // two folders claim the same song ID (the first, by folder name, wins)
        FolderNameMismatch, // songs/<folder> holds a song with another ID
        MissingLinkedSong,  // a section links to a song that isn't in the library
        MissingLinkedSection,
        LinkMismatch,       // linked section's tempo, time signature or key differs from its neighbour's
    };
    Kind kind;
    std::string folder;  // relative to the music folder
    std::string message; // for people
};

struct LibraryScan {
    MusicLibrary library;
    std::vector<LibraryProblem> problems;
};

// Reads every <music>/songs/*/song.json.
LibraryScan ScanMusicFolder(const std::filesystem::path& musicFolder);

std::string WriteLibraryJson(const MusicLibrary& library);
// Nullopt (and a message) if the text isn't a valid index.
std::optional<MusicLibrary> ParseLibraryJson(std::string_view text, std::string& error);
// Writes <music>/library.json atomically.
bool SaveLibrary(const std::filesystem::path& musicFolder, const MusicLibrary& library, std::string& error);
std::optional<MusicLibrary> LoadLibrary(const std::filesystem::path& musicFolder, std::string& error);

} // namespace rgsdaw::songfile
