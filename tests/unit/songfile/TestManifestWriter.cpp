#include "rgsdaw/songfile/ManifestWriter.h"
#include "rgsdaw/songfile/SongFolder.h"

#include <doctest/doctest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>

using namespace rgsdaw::songfile;
namespace fs = std::filesystem;

namespace {

SongManifest MakeFullSong() {
    SongManifest song;
    song.id = SongId{"titans-main-theme"};
    song.title = "Titans Main Theme";
    song.sampleRate = 48000;

    SectionAudio verse;
    verse.tempoBpm = 168.0;
    verse.timeSignature = {4, 4};
    verse.key = MusicalKey{PitchClass::E, KeyMode::Minor};
    verse.barCount = 8;
    verse.tailSeconds = 2.5;
    verse.stems = {{StemId{"drums"}, StemBus::Drums, "stems/verse-a/drums.ogg"},
                   {StemId{"vocals"}, StemBus::Vocals, "stems/verse-a/vocals.ogg"}};
    verse.loudness = Loudness{-14.25, -1.0};
    verse.vocalPhrases = {{0, 4}, {4, 4}};
    song.sections.push_back({SectionId{"verse-a"}, SectionKind::Verse, {"vocal"}, verse});

    SectionAudio breakdown;
    breakdown.tempoBpm = 84.5;
    breakdown.timeSignature = {7, 8};
    breakdown.barCount = 4;
    breakdown.stems = {{StemId{"drums"}, StemBus::Drums, "stems/breakdown-1/drums.ogg"}};
    song.sections.push_back({SectionId{"breakdown-1"}, SectionKind::Breakdown, {}, breakdown});

    song.sections.push_back({SectionId{"borrowed-solo"}, SectionKind::Solo, {},
                             SectionLink{SongId{"other-song"}, SectionId{"solo-2"}}});
    return song;
}

// A fresh, empty folder under the system temp dir, removed on destruction.
struct TempFolder {
    fs::path path;
    TempFolder() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path()
             / ("rgsdaw-songfile-test-" + std::to_string(counter++) + "-"
                + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::remove_all(path);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void Touch(const fs::path& file) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "x";
}

} // namespace

TEST_SUITE("songfile/ManifestWriter") {

TEST_CASE("write then parse gives back the same manifest") {
    const SongManifest song = MakeFullSong();
    const ParseResult result = ParseManifest(WriteManifest(song));
    REQUIRE(result.Ok());
    CHECK(*result.manifest == song);
}

TEST_CASE("writing is deterministic") {
    const SongManifest song = MakeFullSong();
    const std::string first = WriteManifest(song);
    CHECK(first == WriteManifest(song));
    CHECK(first == WriteManifest(*ParseManifest(first).manifest));
    CHECK(first.back() == '\n');
}

TEST_CASE("fields come out in schema order and unset optionals are left out") {
    const std::string text = WriteManifest(MakeFullSong());
    CHECK(text.find("\"schemaVersion\"") < text.find("\"id\""));
    CHECK(text.find("\"id\"") < text.find("\"title\""));
    CHECK(text.find("\"title\"") < text.find("\"sections\""));

    SongManifest bare = MakeFullSong();
    bare.sections.resize(2);
    const std::string bareText = WriteManifest(bare);
    const auto breakdownAt = bareText.find("breakdown-1");
    REQUIRE(breakdownAt != std::string::npos);
    const std::string breakdownPart = bareText.substr(breakdownAt);
    CHECK(breakdownPart.find("\"key\"") == std::string::npos);
    CHECK(breakdownPart.find("\"tailSeconds\"") == std::string::npos);
    CHECK(breakdownPart.find("\"loudness\"") == std::string::npos);
    CHECK(breakdownPart.find("\"tags\"") == std::string::npos);
}

TEST_CASE("ValidateManifest applies the parser's rules") {
    CHECK(ValidateManifest(MakeFullSong()).empty());

    SongManifest bad = MakeFullSong();
    bad.id = SongId{"Not Kebab"};
    std::get<SectionAudio>(bad.sections[0].source).stems[0].file = "../escape.ogg";
    const auto errors = ValidateManifest(bad);
    REQUIRE(errors.size() == 2);
    CHECK(errors[0].path == "/id");
    CHECK(errors[1].path == "/sections/0/stems/0/file");
}

} // TEST_SUITE

TEST_SUITE("songfile/SongFolder") {

TEST_CASE("save then load round-trips through a real folder") {
    TempFolder folder;
    const SongManifest song = MakeFullSong();
    const SaveResult saved = SaveSongFolder(folder.path / "titans-main-theme", song);
    REQUIRE(saved.Ok());
    CHECK(fs::exists(folder.path / "titans-main-theme" / "song.json"));
    CHECK_FALSE(fs::exists(folder.path / "titans-main-theme" / "song.json.tmp"));

    const ParseResult loaded = LoadSongFolder(folder.path / "titans-main-theme");
    REQUIRE(loaded.Ok());
    CHECK(*loaded.manifest == song);
}

TEST_CASE("saving an invalid manifest writes nothing") {
    TempFolder folder;
    SongManifest bad = MakeFullSong();
    bad.title.clear();
    const SaveResult saved = SaveSongFolder(folder.path, bad);
    CHECK_FALSE(saved.Ok());
    CHECK_FALSE(fs::exists(folder.path / "song.json"));
}

TEST_CASE("saving over an existing manifest replaces it") {
    TempFolder folder;
    SongManifest song = MakeFullSong();
    REQUIRE(SaveSongFolder(folder.path, song).Ok());
    song.title = "Renamed";
    REQUIRE(SaveSongFolder(folder.path, song).Ok());
    CHECK(LoadSongFolder(folder.path).manifest->title == "Renamed");
}

TEST_CASE("loading a folder with no manifest reports it") {
    TempFolder folder;
    fs::create_directories(folder.path);
    const ParseResult loaded = LoadSongFolder(folder.path);
    CHECK_FALSE(loaded.Ok());
    REQUIRE(loaded.errors.size() == 1);
    CHECK(loaded.errors[0].path.empty());
}

TEST_CASE("FindMissingStemFiles lists only files that aren't there") {
    TempFolder folder;
    const SongManifest song = MakeFullSong();
    Touch(folder.path / "stems/verse-a/drums.ogg");
    Touch(folder.path / "stems/breakdown-1/drums.ogg");
    const auto missing = FindMissingStemFiles(folder.path, song);
    REQUIRE(missing.size() == 1);
    CHECK(missing[0] == "stems/verse-a/vocals.ogg");
}

} // TEST_SUITE
