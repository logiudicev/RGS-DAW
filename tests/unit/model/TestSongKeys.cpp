// Keys in the song manifest: every scale and tonic survives a manifest round
// trip, older major/minor files still read, and a section's key comes from
// its pattern's key.

#include "rgsdaw/model/SongKeys.h"
#include "rgsdaw/songfile/ManifestParser.h"
#include "rgsdaw/songfile/ManifestWriter.h"

#include <doctest/doctest.h>

#include <string>
#include <variant>

using namespace rgsdaw;

namespace {

songfile::SongManifest OneSection(songfile::MusicalKey key) {
    songfile::SongManifest song;
    song.id = songfile::SongId{"key-test"};
    song.title = "Key test";
    song.sampleRate = 48000;
    songfile::SectionAudio audio;
    audio.tempoBpm = 120.0;
    audio.timeSignature = {4, 4};
    audio.key = key;
    audio.barCount = 4;
    audio.stems = {{songfile::StemId{"drums"}, songfile::StemBus::Drums, "stems/a/drums.ogg"}};
    song.sections.push_back({songfile::SectionId{"a"}, songfile::SectionKind::Verse, {}, audio});
    return song;
}

std::string ManifestWithMode(const std::string& mode) {
    return std::string(R"({"schemaVersion": 1, "id": "old", "title": "Old", "sampleRate": 48000, "sections": [
        {"id": "a", "kind": "verse", "tempoBpm": 120, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
         "key": {"tonic": "A", "mode": ")") + mode + R"("}, "bars": 4,
         "stems": [{"id": "drums", "bus": "drums", "file": "stems/a/drums.ogg"}]}]})";
}

} // namespace

TEST_SUITE("model/SongKeys") {

TEST_CASE("every scale and tonic converts to the manifest and back") {
    for (const model::Scale scale : model::kAllScales) {
        for (int tonic = 0; tonic < 12; ++tonic) {
            const model::MusicalKey key{tonic, scale};
            CAPTURE(model::KeyLabel(key));
            CHECK(model::FromSongKey(model::ToSongKey(key)) == key);
        }
    }
}

TEST_CASE("every scale's manifest spelling matches the project file's, except minor stays \"minor\"") {
    for (const model::Scale scale : model::kAllScales) {
        const std::string_view song = songfile::ToString(model::ToSongKey({0, scale}).mode);
        CAPTURE(model::ScaleId(scale));
        if (scale == model::Scale::NaturalMinor) CHECK(song == "minor"); // older readers know this one
        else CHECK(song == model::ScaleId(scale));
        CHECK(songfile::ParseKeyMode(model::ScaleId(scale)).has_value()); // both spellings read
    }
}

TEST_CASE("a manifest round trips every key through its JSON") {
    for (const model::Scale scale : model::kAllScales) {
        for (int tonic = 0; tonic < 12; ++tonic) {
            const songfile::MusicalKey key = model::ToSongKey({tonic, scale});
            const auto parsed = songfile::ParseManifest(songfile::WriteManifest(OneSection(key)));
            REQUIRE(parsed.Ok());
            const auto& audio = std::get<songfile::SectionAudio>(parsed.manifest->sections[0].source);
            REQUIRE(audio.key.has_value());
            CHECK(*audio.key == key);
        }
    }
}

TEST_CASE("older files with major or minor still read, and unknown modes are refused") {
    auto read = [](const std::string& mode) { return songfile::ParseManifest(ManifestWithMode(mode)); };
    const auto major = read("major");
    REQUIRE(major.Ok());
    CHECK(model::FromSongKey(*std::get<songfile::SectionAudio>(major.manifest->sections[0].source).key) ==
          model::MusicalKey{9, model::Scale::Major});
    const auto minor = read("minor");
    REQUIRE(minor.Ok());
    CHECK(model::FromSongKey(*std::get<songfile::SectionAudio>(minor.manifest->sections[0].source).key) ==
          model::MusicalKey{9, model::Scale::NaturalMinor});
    CHECK(read("phrygian-dominant").Ok());
    const auto bad = read("klingon");
    CHECK_FALSE(bad.Ok());
    REQUIRE_FALSE(bad.errors.empty());
    CHECK(bad.errors.front().message.find("phrygian-dominant") != std::string::npos); // lists what is allowed
}

TEST_CASE("a section's key comes from its pattern's key, else the song key") {
    model::Project project;
    project.key = {4, model::Scale::Major}; // E major
    const std::uint32_t first = project.patterns.front().id;
    CHECK(model::SectionKeyForPattern(project, first) == songfile::MusicalKey{songfile::PitchClass::E, songfile::KeyMode::Major});
    project.patterns.front().key = model::MusicalKey{4, model::Scale::PhrygianDominant};
    CHECK(model::SectionKeyForPattern(project, first) ==
          songfile::MusicalKey{songfile::PitchClass::E, songfile::KeyMode::PhrygianDominant});
    // Changing the song key doesn't move a pattern with its own key...
    project.key = {0, model::Scale::Dorian};
    CHECK(model::SectionKeyForPattern(project, first).mode == songfile::KeyMode::PhrygianDominant);
    // ...and a pattern without one follows the song.
    project.patterns.front().key.reset();
    CHECK(model::SectionKeyForPattern(project, first) == songfile::MusicalKey{songfile::PitchClass::C, songfile::KeyMode::Dorian});
}

} // TEST_SUITE
