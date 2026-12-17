// The music folder index (library.json) and the checks a scan makes.

#include "rgsdaw/songfile/MusicLibrary.h"
#include "rgsdaw/songfile/SongFolder.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <random>

using namespace rgsdaw::songfile;
namespace fs = std::filesystem;

namespace {

struct TempMusic {
    fs::path path;
    TempMusic() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("rgsdaw-music-" + std::to_string(rd()));
        fs::create_directories(path / "songs");
    }
    ~TempMusic() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

SectionAudio Audio(double bpm, PitchClass tonic) {
    SectionAudio a;
    a.tempoBpm = bpm;
    a.key = MusicalKey{tonic, KeyMode::Minor};
    a.barCount = 4;
    a.stems = {{StemId{"drums"}, StemBus::Drums, "stems/x/drums.wav"}};
    return a;
}

SongManifest Song(const std::string& id, std::vector<Section> sections) {
    SongManifest m;
    m.id = SongId{id};
    m.title = id + " title";
    m.sections = std::move(sections);
    return m;
}

void Save(const fs::path& music, const std::string& folder, const SongManifest& m) {
    const SaveResult r = SaveSongFolder(music / "songs" / folder, m);
    REQUIRE_MESSAGE(r.Ok(), (r.errors.empty() ? "" : r.errors.front().message));
}

bool Has(const LibraryScan& s, LibraryProblem::Kind kind, const std::string& text) {
    for (const LibraryProblem& p : s.problems) {
        if (p.kind == kind && p.message.find(text) != std::string::npos) return true;
    }
    return false;
}

} // namespace

TEST_SUITE("songfile/MusicLibrary") {

TEST_CASE("a scan lists every song folder by id, with its sections") {
    TempMusic music;
    Save(music.path, "titans", Song("titans", {{SectionId{"verse"}, SectionKind::Verse, {}, Audio(168, PitchClass::E)},
                                               {SectionId{"chorus"}, SectionKind::Chorus, {}, Audio(168, PitchClass::E)}}));
    Save(music.path, "boss", Song("boss", {{SectionId{"intro"}, SectionKind::Intro, {}, Audio(140, PitchClass::D)}}));
    const LibraryScan scan = ScanMusicFolder(music.path);
    CHECK(scan.problems.empty());
    REQUIRE(scan.library.songs.size() == 2);
    CHECK(scan.library.songs[0].id.value == "boss"); // sorted
    CHECK(scan.library.songs[1].folder == "songs/titans");
    CHECK(scan.library.songs[1].title == "titans title");
    CHECK(scan.library.songs[1].sections == std::vector<SectionId>{{"verse"}, {"chorus"}});
    REQUIRE(scan.library.Find("titans") != nullptr);
    CHECK(scan.library.Find("nope") == nullptr);
}

TEST_CASE("library.json round-trips and rejects what isn't an index") {
    TempMusic music;
    MusicLibrary lib;
    lib.songs = {{SongId{"boss"}, "Boss", "songs/boss", {{"intro"}, {"loop"}}}};
    std::string error;
    REQUIRE_MESSAGE(SaveLibrary(music.path, lib, error), error);
    const auto back = LoadLibrary(music.path, error);
    REQUIRE_MESSAGE(back, error);
    CHECK(*back == lib);
    CHECK(WriteLibraryJson(lib).find("\"folder\": \"songs/boss\"") != std::string::npos);
    CHECK(!ParseLibraryJson("[]", error));
    CHECK(!ParseLibraryJson(R"({"schemaVersion": 2, "songs": []})", error));
    CHECK(!ParseLibraryJson(R"({"schemaVersion": 1, "songs": [{"id": "Not Valid", "folder": "x"}]})", error));
    CHECK(!ParseLibraryJson("{nope", error));
    CHECK(!LoadLibrary(music.path / "elsewhere", error));
}

TEST_CASE("a scan reports broken manifests, duplicate ids and misnamed folders") {
    TempMusic music;
    Save(music.path, "a", Song("a", {{SectionId{"verse"}, SectionKind::Verse, {}, Audio(120, PitchClass::C)}}));
    Save(music.path, "b-copy", Song("a", {{SectionId{"verse"}, SectionKind::Verse, {}, Audio(120, PitchClass::C)}}));
    Save(music.path, "old-name", Song("new-name", {{SectionId{"verse"}, SectionKind::Verse, {}, Audio(120, PitchClass::C)}}));
    fs::create_directories(music.path / "songs" / "broken");
    { std::ofstream(music.path / "songs" / "broken" / "song.json") << "{"; }
    fs::create_directories(music.path / "songs" / "not-a-song"); // no manifest: not a song folder
    const LibraryScan scan = ScanMusicFolder(music.path);
    CHECK(scan.library.songs.size() == 2); // a, new-name
    CHECK(Has(scan, LibraryProblem::Kind::DuplicateId, "songs/b-copy"));
    CHECK(Has(scan, LibraryProblem::Kind::FolderNameMismatch, "songs/new-name"));
    CHECK(Has(scan, LibraryProblem::Kind::UnreadableManifest, "songs/broken"));
    CHECK(scan.problems.size() == 3);
}

TEST_CASE("links: missing songs and sections, links to links, tempo and key mismatches") {
    TempMusic music;
    Save(music.path, "host", Song("host", {
        {SectionId{"verse"}, SectionKind::Verse, {}, Audio(168, PitchClass::E)},
        {SectionId{"good"}, SectionKind::Solo, {}, SectionLink{SongId{"donor"}, SectionId{"riff"}}},
        {SectionId{"slow"}, SectionKind::Solo, {}, SectionLink{SongId{"donor"}, SectionId{"half-time"}}},
        {SectionId{"gone"}, SectionKind::Solo, {}, SectionLink{SongId{"ghost"}, SectionId{"x"}}},
        {SectionId{"typo"}, SectionKind::Solo, {}, SectionLink{SongId{"donor"}, SectionId{"rif"}}},
        {SectionId{"chain"}, SectionKind::Solo, {}, SectionLink{SongId{"donor"}, SectionId{"borrowed"}}},
    }));
    Save(music.path, "donor", Song("donor", {
        {SectionId{"riff"}, SectionKind::Verse, {}, Audio(168, PitchClass::E)},
        {SectionId{"half-time"}, SectionKind::Breakdown, {}, Audio(84, PitchClass::G)},
        {SectionId{"borrowed"}, SectionKind::Solo, {}, SectionLink{SongId{"host"}, SectionId{"verse"}}},
    }));
    const LibraryScan scan = ScanMusicFolder(music.path);
    CHECK(Has(scan, LibraryProblem::Kind::MissingLinkedSong, "host:gone links to ghost:x"));
    CHECK(Has(scan, LibraryProblem::Kind::MissingLinkedSection, "host:typo links to donor:rif"));
    CHECK(Has(scan, LibraryProblem::Kind::MissingLinkedSection, "itself a link"));
    CHECK(Has(scan, LibraryProblem::Kind::LinkMismatch, "host:slow borrows donor:half-time: tempo 84 vs 168 BPM, key G minor vs E minor"));
    CHECK_FALSE(Has(scan, LibraryProblem::Kind::LinkMismatch, "host:good"));
    // donor:borrowed sits after donor's half-time section, so host:verse doesn't fit there either.
    CHECK(Has(scan, LibraryProblem::Kind::LinkMismatch, "donor:borrowed borrows host:verse: tempo 168 vs 84 BPM"));
    CHECK(scan.problems.size() == 5);
}

TEST_CASE("no songs folder: an empty library, no problems") {
    const LibraryScan scan = ScanMusicFolder(fs::temp_directory_path() / "rgsdaw-no-such-music-folder");
    CHECK(scan.library.songs.empty());
    CHECK(scan.problems.empty());
}

} // TEST_SUITE
