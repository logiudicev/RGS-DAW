// songfile-check: validates song folders from the command line.
//
//   songfile-check <song-folder> [<song-folder> ...]
//
// For each folder: parses song.json, reports every problem with its JSON path,
// and lists stem files the manifest names that are missing on disk. When
// several folders are given, links between them are checked too (a link to a
// song that wasn't given is reported as not checked, not as an error).
//
// Exit code: 0 all good, 1 problems found, 2 bad usage.

#include "rgsdaw/songfile/SongFolder.h"

#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace fs = std::filesystem;
using namespace rgsdaw::songfile;

namespace {

struct Loaded {
    fs::path folder;
    SongManifest manifest;
};

void PrintProblem(const fs::path& folder, const std::string& where, const std::string& message) {
    std::printf("%s: %s%s%s\n", folder.string().c_str(), where.c_str(), where.empty() ? "" : ": ",
                message.c_str());
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: songfile-check <song-folder> [<song-folder> ...]\n");
        return 2;
    }

    bool problems = false;
    std::vector<Loaded> songs;

    for (int i = 1; i < argc; ++i) {
        const fs::path folder = argv[i];
        ParseResult result = LoadSongFolder(folder);
        if (!result.Ok()) {
            problems = true;
            for (const ParseError& error : result.errors) {
                PrintProblem(folder, error.path, error.message);
            }
            continue;
        }
        for (const std::string& missing : FindMissingStemFiles(folder, *result.manifest)) {
            problems = true;
            PrintProblem(folder, missing, "stem file is missing");
        }
        songs.push_back({folder, std::move(*result.manifest)});
    }

    // Song id -> its manifest, for checking links between the given folders.
    std::map<std::string, const SongManifest*> byId;
    for (const Loaded& song : songs) {
        const auto [it, inserted] = byId.emplace(song.manifest.id.value, &song.manifest);
        if (!inserted) {
            problems = true;
            PrintProblem(song.folder, "/id", "song id \"" + song.manifest.id.value
                                                 + "\" is used by another folder too");
        }
    }

    for (const Loaded& song : songs) {
        for (std::size_t s = 0; s < song.manifest.sections.size(); ++s) {
            const Section& section = song.manifest.sections[s];
            const auto* link = std::get_if<SectionLink>(&section.source);
            if (link == nullptr) {
                continue;
            }
            const std::string where = "/sections/" + std::to_string(s) + "/link";
            const auto target = byId.find(link->song.value);
            if (target == byId.end()) {
                std::printf("%s: %s: note: song \"%s\" not given, link not checked\n",
                            song.folder.string().c_str(), where.c_str(), link->song.value.c_str());
                continue;
            }
            bool found = false;
            for (const Section& other : target->second->sections) {
                if (other.id == link->section) {
                    found = std::holds_alternative<SectionAudio>(other.source);
                    if (!found) {
                        problems = true;
                        PrintProblem(song.folder, where, "links to \"" + link->song.value + ":"
                                                             + link->section.value
                                                             + "\", which is itself a link");
                        found = true; // reported; don't also report it as missing
                    }
                    break;
                }
            }
            if (!found) {
                problems = true;
                PrintProblem(song.folder, where, "song \"" + link->song.value
                                                     + "\" has no section \"" + link->section.value + "\"");
            }
        }
    }

    if (!problems) {
        std::printf("ok: %zu song folder(s) checked\n", songs.size());
    }
    return problems ? 1 : 0;
}
