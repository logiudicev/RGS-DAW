#include "rgsdaw/songfile/MusicLibrary.h"

#include "rgsdaw/songfile/Enums.h"
#include "rgsdaw/songfile/ManifestParser.h"
#include "rgsdaw/songfile/SongFolder.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>

namespace rgsdaw::songfile {

namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;

const LibraryEntry* MusicLibrary::Find(std::string_view songId) const {
    for (const LibraryEntry& e : songs) {
        if (e.id.value == songId) return &e;
    }
    return nullptr;
}

namespace {

std::string KeyText(const MusicalKey& k) {
    return std::string(ToString(k.tonic)) + " " + std::string(ToString(k.mode));
}

// The section a link sits next to: the nearest audio section before it in
// its song, else the first after it.
const SectionAudio* Neighbour(const SongManifest& song, std::size_t linkIndex) {
    for (std::size_t i = linkIndex; i-- > 0;) {
        if (const auto* a = std::get_if<SectionAudio>(&song.sections[i].source)) return a;
    }
    for (std::size_t i = linkIndex + 1; i < song.sections.size(); ++i) {
        if (const auto* a = std::get_if<SectionAudio>(&song.sections[i].source)) return a;
    }
    return nullptr;
}

} // namespace

LibraryScan ScanMusicFolder(const fs::path& musicFolder) {
    LibraryScan scan;
    std::vector<fs::path> folders;
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator(musicFolder / kSongsFolderName, ec)) {
        if (e.is_directory(ec) && fs::exists(e.path() / kManifestFileName, ec)) folders.push_back(e.path());
    }
    std::sort(folders.begin(), folders.end());

    std::map<std::string, SongManifest> songs; // by id
    std::map<std::string, std::string> folderOf;
    for (const fs::path& folder : folders) {
        const std::string rel = std::string(kSongsFolderName) + "/" + folder.filename().string();
        ParseResult loaded = LoadSongFolder(folder);
        if (!loaded.manifest) {
            const std::string why = loaded.errors.empty() ? "it doesn't load" : loaded.errors.front().message;
            scan.problems.push_back({LibraryProblem::Kind::UnreadableManifest, rel, rel + "/song.json can't be read: " + why});
            continue;
        }
        const SongManifest& m = *loaded.manifest;
        if (songs.contains(m.id.value)) {
            scan.problems.push_back({LibraryProblem::Kind::DuplicateId, rel,
                                     rel + " has the same song ID as " + folderOf[m.id.value] + " (" + m.id.value + "); it's left out"});
            continue;
        }
        if (folder.filename().string() != m.id.value) {
            scan.problems.push_back({LibraryProblem::Kind::FolderNameMismatch, rel,
                                     rel + " holds the song " + m.id.value + "; its folder should be songs/" + m.id.value});
        }
        LibraryEntry entry{m.id, m.title, rel, {}};
        for (const Section& s : m.sections) entry.sections.push_back(s.id);
        scan.library.songs.push_back(std::move(entry));
        folderOf[m.id.value] = rel;
        songs.emplace(m.id.value, m);
    }
    std::sort(scan.library.songs.begin(), scan.library.songs.end(),
              [](const LibraryEntry& a, const LibraryEntry& b) { return a.id < b.id; });

    // Links: to songs and sections that exist, in time and key with their neighbours.
    for (const auto& [id, song] : songs) {
        const std::string& rel = folderOf[id];
        for (std::size_t i = 0; i < song.sections.size(); ++i) {
            const auto* link = std::get_if<SectionLink>(&song.sections[i].source);
            if (link == nullptr) continue;
            const std::string where = id + ":" + song.sections[i].id.value;
            const std::string target = link->song.value + ":" + link->section.value;
            const auto other = songs.find(link->song.value);
            if (other == songs.end()) {
                scan.problems.push_back({LibraryProblem::Kind::MissingLinkedSong, rel,
                                         where + " links to " + target + ", but there is no song " + link->song.value});
                continue;
            }
            const Section* borrowed = nullptr;
            for (const Section& s : other->second.sections) {
                if (s.id == link->section) borrowed = &s;
            }
            if (borrowed == nullptr) {
                scan.problems.push_back({LibraryProblem::Kind::MissingLinkedSection, rel,
                                         where + " links to " + target + ", but " + link->song.value + " has no section " + link->section.value});
                continue;
            }
            const auto* audio = std::get_if<SectionAudio>(&borrowed->source);
            if (audio == nullptr) {
                scan.problems.push_back({LibraryProblem::Kind::MissingLinkedSection, rel,
                                         where + " links to " + target + ", which is itself a link; link to the section that holds the audio"});
                continue;
            }
            const SectionAudio* next = Neighbour(song, i);
            if (next == nullptr) continue;
            std::vector<std::string> differ;
            if (std::fabs(audio->tempoBpm - next->tempoBpm) > 0.01) {
                char text[64];
                std::snprintf(text, sizeof text, "tempo %.4g vs %.4g BPM", audio->tempoBpm, next->tempoBpm);
                differ.emplace_back(text);
            }
            if (!(audio->timeSignature == next->timeSignature)) differ.emplace_back("time signature");
            if (audio->key && next->key && !(*audio->key == *next->key)) {
                differ.push_back("key " + KeyText(*audio->key) + " vs " + KeyText(*next->key));
            }
            if (!differ.empty()) {
                std::string list;
                for (const std::string& d : differ) list += (list.empty() ? "" : ", ") + d;
                scan.problems.push_back({LibraryProblem::Kind::LinkMismatch, rel, where + " borrows " + target + ": " + list});
            }
        }
    }
    return scan;
}

std::string WriteLibraryJson(const MusicLibrary& library) {
    Json songs = Json::array();
    for (const LibraryEntry& e : library.songs) {
        Json sections = Json::array();
        for (const SectionId& s : e.sections) sections.push_back(s.value);
        songs.push_back(Json{{"id", e.id.value}, {"title", e.title}, {"folder", e.folder}, {"sections", std::move(sections)}});
    }
    Json out{{"schemaVersion", library.schemaVersion}, {"songs", std::move(songs)}};
    return out.dump(2) + "\n";
}

std::optional<MusicLibrary> ParseLibraryJson(std::string_view text, std::string& error) {
    const Json j = Json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        error = "library.json isn't a JSON object";
        return std::nullopt;
    }
    MusicLibrary lib;
    const auto version = j.find("schemaVersion");
    if (version == j.end() || !version->is_number_integer() || version->get<int>() != kLibrarySchemaVersion) {
        error = "library.json has an unknown schemaVersion";
        return std::nullopt;
    }
    const auto songs = j.find("songs");
    if (songs == j.end() || !songs->is_array()) {
        error = "library.json has no songs list";
        return std::nullopt;
    }
    for (const Json& s : *songs) {
        if (!s.is_object() || !s.contains("id") || !s["id"].is_string() || !s.contains("folder") || !s["folder"].is_string() ||
            !IsValidId(s["id"].get<std::string>())) {
            error = "library.json has a song without a valid id and folder";
            return std::nullopt;
        }
        LibraryEntry e;
        e.id.value = s["id"].get<std::string>();
        e.folder = s["folder"].get<std::string>();
        if (s.contains("title") && s["title"].is_string()) e.title = s["title"].get<std::string>();
        if (s.contains("sections") && s["sections"].is_array()) {
            for (const Json& sec : s["sections"]) {
                if (sec.is_string()) e.sections.push_back(SectionId{sec.get<std::string>()});
            }
        }
        lib.songs.push_back(std::move(e));
    }
    return lib;
}

bool SaveLibrary(const fs::path& musicFolder, const MusicLibrary& library, std::string& error) {
    std::error_code ec;
    fs::create_directories(musicFolder, ec);
    const fs::path finalPath = musicFolder / kLibraryFileName;
    fs::path temp = finalPath;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const std::string text = WriteLibraryJson(library);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) {
            error = "can't write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, finalPath, ec);
    if (ec) {
        error = "can't replace " + finalPath.string() + ": " + ec.message();
        return false;
    }
    return true;
}

std::optional<MusicLibrary> LoadLibrary(const fs::path& musicFolder, std::string& error) {
    std::ifstream in(musicFolder / kLibraryFileName, std::ios::binary);
    if (!in) {
        error = "no " + (musicFolder / kLibraryFileName).string();
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return ParseLibraryJson(text, error);
}

} // namespace rgsdaw::songfile
