#include "rgsdaw/songfile/ManifestParser.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <variant>

using namespace rgsdaw::songfile;

namespace {

// A complete manifest using every field: two audio sections and one link.
constexpr const char* kFullManifest = R"({
  "schemaVersion": 1,
  "id": "titans-main-theme",
  "title": "Titans Main Theme",
  "sampleRate": 48000,
  "sections": [
    {
      "id": "verse-a",
      "kind": "verse",
      "tags": ["high-intensity", "vocal"],
      "tempoBpm": 168,
      "timeSignature": { "beatsPerBar": 4, "beatUnit": 4 },
      "key": { "tonic": "E", "mode": "minor" },
      "bars": 8,
      "tailSeconds": 2.5,
      "stems": [
        { "id": "drums", "bus": "drums", "file": "stems/verse-a/drums.ogg" },
        { "id": "rhythm-gtr", "bus": "guitars", "file": "stems/verse-a/rhythm-gtr.ogg" },
        { "id": "vocals", "bus": "vocals", "file": "stems/verse-a/vocals.ogg" }
      ],
      "loudness": { "integratedLufs": -14.2, "truePeakDbtp": -1.0 },
      "vocalPhrases": [ { "startBar": 0, "bars": 4 }, { "startBar": 4, "bars": 4 } ]
    },
    {
      "id": "breakdown-1",
      "kind": "breakdown",
      "tempoBpm": 84.5,
      "timeSignature": { "beatsPerBar": 7, "beatUnit": 8 },
      "bars": 4,
      "stems": [ { "id": "drums", "bus": "drums", "file": "stems/breakdown-1/drums.ogg" } ]
    },
    {
      "id": "borrowed-solo",
      "kind": "solo",
      "link": { "song": "other-song", "section": "solo-2" }
    }
  ]
})";

constexpr const char* kMinimalManifest = R"({
  "schemaVersion": 1,
  "id": "tiny",
  "title": "Tiny",
  "sampleRate": 44100,
  "sections": [
    { "id": "a", "kind": "other", "tempoBpm": 120,
      "timeSignature": { "beatsPerBar": 4, "beatUnit": 4 }, "bars": 1,
      "stems": [ { "id": "mix", "bus": "other", "file": "a.wav" } ] }
  ]
})";

bool HasErrorAt(const ParseResult& result, const std::string& path) {
    return std::any_of(result.errors.begin(), result.errors.end(),
                       [&](const ParseError& e) { return e.path == path; });
}

// Builds a manifest whose first section is the given JSON object text.
std::string WithSection(const std::string& sectionJson) {
    return R"({"schemaVersion":1,"id":"s","title":"S","sampleRate":48000,"sections":[)"
         + sectionJson + "]}";
}

constexpr const char* kGoodSectionStart =
    R"("id":"a","kind":"verse","tempoBpm":120,"timeSignature":{"beatsPerBar":4,"beatUnit":4},)";
constexpr const char* kOneStem = R"("stems":[{"id":"d","bus":"drums","file":"d.ogg"}])";

} // namespace

TEST_SUITE("songfile/ManifestParser") {

TEST_CASE("a full manifest parses into the expected values") {
    const ParseResult result = ParseManifest(kFullManifest);
    REQUIRE_MESSAGE(result.Ok(), (result.errors.empty() ? "" : result.errors[0].path + ": " + result.errors[0].message));
    const SongManifest& song = *result.manifest;

    CHECK(song.schemaVersion == 1);
    CHECK(song.id.value == "titans-main-theme");
    CHECK(song.title == "Titans Main Theme");
    CHECK(song.sampleRate == 48000u);
    REQUIRE(song.sections.size() == 3);

    const Section& verse = song.sections[0];
    CHECK(verse.id.value == "verse-a");
    CHECK(verse.kind == SectionKind::Verse);
    CHECK(verse.tags == std::vector<std::string>{"high-intensity", "vocal"});
    REQUIRE(std::holds_alternative<SectionAudio>(verse.source));
    const auto& audio = std::get<SectionAudio>(verse.source);
    CHECK(audio.tempoBpm == doctest::Approx(168.0));
    CHECK(audio.timeSignature == TimeSignature{4, 4});
    CHECK(audio.key == MusicalKey{PitchClass::E, KeyMode::Minor});
    CHECK(audio.barCount == 8u);
    CHECK(audio.tailSeconds == doctest::Approx(2.5));
    REQUIRE(audio.stems.size() == 3);
    CHECK(audio.stems[1] == Stem{StemId{"rhythm-gtr"}, StemBus::Guitars, "stems/verse-a/rhythm-gtr.ogg"});
    REQUIRE(audio.loudness.has_value());
    CHECK(audio.loudness->integratedLufs == doctest::Approx(-14.2));
    CHECK(audio.vocalPhrases == std::vector<VocalPhrase>{{0, 4}, {4, 4}});

    const auto& breakdown = std::get<SectionAudio>(song.sections[1].source);
    CHECK(breakdown.timeSignature == TimeSignature{7, 8});
    CHECK_FALSE(breakdown.key.has_value());
    CHECK(breakdown.tailSeconds == doctest::Approx(0.0));
    CHECK_FALSE(breakdown.loudness.has_value());

    const Section& borrowed = song.sections[2];
    REQUIRE(std::holds_alternative<SectionLink>(borrowed.source));
    CHECK(std::get<SectionLink>(borrowed.source) == SectionLink{SongId{"other-song"}, SectionId{"solo-2"}});
}

TEST_CASE("a minimal manifest with only required fields parses") {
    const ParseResult result = ParseManifest(kMinimalManifest);
    CHECK(result.Ok());
    CHECK(result.errors.empty());
}

TEST_CASE("text that is not JSON, or not an object, is rejected") {
    CHECK(HasErrorAt(ParseManifest("{ not json"), ""));
    CHECK(HasErrorAt(ParseManifest("[1, 2, 3]"), ""));
    CHECK(HasErrorAt(ParseManifest(""), ""));
}

TEST_CASE("schemaVersion is checked before anything else") {
    SUBCASE("missing") {
        const auto r = ParseManifest(R"({"id":"x"})");
        CHECK(HasErrorAt(r, "/schemaVersion"));
        CHECK(r.errors.size() == 1);
    }
    SUBCASE("newer than this program, with fields it doesn't know") {
        const auto r = ParseManifest(R"({"schemaVersion":2,"brandNewField":true})");
        REQUIRE(r.errors.size() == 1);
        CHECK(r.errors[0].path == "/schemaVersion");
        CHECK(r.errors[0].message.find("update the program") != std::string::npos);
    }
    SUBCASE("zero") {
        CHECK(HasErrorAt(ParseManifest(R"({"schemaVersion":0})"), "/schemaVersion"));
    }
    SUBCASE("not a whole number") {
        CHECK(HasErrorAt(ParseManifest(R"({"schemaVersion":"1"})"), "/schemaVersion"));
        CHECK(HasErrorAt(ParseManifest(R"({"schemaVersion":1.5})"), "/schemaVersion"));
    }
}

TEST_CASE("all problems are reported at once, with paths") {
    const auto r = ParseManifest(
        R"({"schemaVersion":1,"id":"Bad_Id","title":"","sampleRate":12,"sections":[],"extra":1})");
    CHECK_FALSE(r.Ok());
    CHECK(HasErrorAt(r, "/id"));
    CHECK(HasErrorAt(r, "/title"));
    CHECK(HasErrorAt(r, "/sampleRate"));
    CHECK(HasErrorAt(r, "/sections"));
    CHECK(HasErrorAt(r, "/extra"));
}

TEST_CASE("missing required top-level fields are each reported") {
    const auto r = ParseManifest(R"({"schemaVersion":1})");
    CHECK(HasErrorAt(r, "/id"));
    CHECK(HasErrorAt(r, "/title"));
    CHECK(HasErrorAt(r, "/sampleRate"));
    CHECK(HasErrorAt(r, "/sections"));
}

TEST_CASE("unknown fields are rejected at every level") {
    CHECK(HasErrorAt(ParseManifest(WithSection(std::string("{") + kGoodSectionStart
                                               + R"("bars":1,"tempoBPM":1,)" + kOneStem + "}")),
                     "/sections/0/tempoBPM"));
    CHECK(HasErrorAt(ParseManifest(WithSection(std::string("{") + kGoodSectionStart
                                               + R"("bars":1,"stems":[{"id":"d","bus":"drums","file":"d.ogg","gain":2}]})")),
                     "/sections/0/stems/0/gain"));
}

TEST_CASE("section values outside their ranges are rejected") {
    SUBCASE("tempo") {
        const auto r = ParseManifest(WithSection(
            R"({"id":"a","kind":"verse","tempoBpm":1680,"timeSignature":{"beatsPerBar":4,"beatUnit":4},"bars":1,)"
            + std::string(kOneStem) + "}"));
        CHECK(HasErrorAt(r, "/sections/0/tempoBpm"));
    }
    SUBCASE("beat unit not a power of two") {
        const auto r = ParseManifest(WithSection(
            R"({"id":"a","kind":"verse","tempoBpm":120,"timeSignature":{"beatsPerBar":4,"beatUnit":3},"bars":1,)"
            + std::string(kOneStem) + "}"));
        CHECK(HasErrorAt(r, "/sections/0/timeSignature/beatUnit"));
    }
    SUBCASE("zero bars") {
        const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart + R"("bars":0,)" + kOneStem + "}"));
        CHECK(HasErrorAt(r, "/sections/0/bars"));
    }
    SUBCASE("negative tail") {
        const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart
                                                 + R"("bars":1,"tailSeconds":-1,)" + kOneStem + "}"));
        CHECK(HasErrorAt(r, "/sections/0/tailSeconds"));
    }
    SUBCASE("no stems") {
        const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart + R"("bars":1,"stems":[]})"));
        CHECK(HasErrorAt(r, "/sections/0/stems"));
    }
}

TEST_CASE("unknown enum values name the allowed ones") {
    const auto r = ParseManifest(WithSection(
        R"({"id":"a","kind":"hook","tempoBpm":120,"timeSignature":{"beatsPerBar":4,"beatUnit":4},"bars":1,)"
        + std::string(kOneStem) + "}"));
    REQUIRE(HasErrorAt(r, "/sections/0/kind"));
    CHECK(r.errors[0].message.find("breakdown") != std::string::npos);
}

TEST_CASE("duplicate ids are rejected") {
    SUBCASE("sections") {
        const std::string section = std::string("{") + kGoodSectionStart + R"("bars":1,)" + kOneStem + "}";
        CHECK(HasErrorAt(ParseManifest(WithSection(section + "," + section)), "/sections/1/id"));
    }
    SUBCASE("stems within a section") {
        const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart
            + R"("bars":1,"stems":[{"id":"d","bus":"drums","file":"a.ogg"},{"id":"d","bus":"bass","file":"b.ogg"}]})"));
        CHECK(HasErrorAt(r, "/sections/0/stems/1/id"));
    }
    SUBCASE("tags") {
        const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart
            + R"("bars":1,"tags":["loud","loud"],)" + kOneStem + "}"));
        CHECK(HasErrorAt(r, "/sections/0/tags/1"));
    }
}

TEST_CASE("stem files must stay inside the song folder") {
    const auto r = ParseManifest(WithSection(std::string("{") + kGoodSectionStart
        + R"("bars":1,"stems":[{"id":"d","bus":"drums","file":"../other-song/d.ogg"}]})"));
    CHECK(HasErrorAt(r, "/sections/0/stems/0/file"));
}

TEST_CASE("vocal phrases must be in order, not overlap, and fit the section") {
    auto parse = [](const char* phrases) {
        return ParseManifest(WithSection(std::string("{") + kGoodSectionStart + R"("bars":8,"vocalPhrases":)"
                                         + phrases + "," + kOneStem + "}"));
    };
    CHECK(parse(R"([{"startBar":0,"bars":8}])").Ok());
    CHECK(parse(R"([{"startBar":0,"bars":2},{"startBar":2,"bars":2}])").Ok());
    CHECK(HasErrorAt(parse(R"([{"startBar":6,"bars":4}])"), "/sections/0/vocalPhrases/0"));
    CHECK(HasErrorAt(parse(R"([{"startBar":0,"bars":4},{"startBar":3,"bars":2}])"), "/sections/0/vocalPhrases/1"));
    CHECK(HasErrorAt(parse(R"([{"startBar":4,"bars":2},{"startBar":0,"bars":2}])"), "/sections/0/vocalPhrases/1"));
    CHECK(HasErrorAt(parse(R"([{"startBar":0,"bars":0}])"), "/sections/0/vocalPhrases/0/bars"));
}

TEST_CASE("a linked section may not also carry audio fields") {
    const auto r = ParseManifest(WithSection(
        R"({"id":"a","kind":"solo","link":{"song":"x","section":"y"},"bars":4})"));
    CHECK(HasErrorAt(r, "/sections/0/bars"));
}

TEST_CASE("a linked section needs a valid song and section id") {
    const auto r = ParseManifest(WithSection(R"({"id":"a","kind":"solo","link":{"song":"X Y"}})"));
    CHECK(HasErrorAt(r, "/sections/0/link/song"));
    CHECK(HasErrorAt(r, "/sections/0/link/section"));
}

TEST_CASE("IsValidId accepts kebab-case only") {
    CHECK(IsValidId("verse-a"));
    CHECK(IsValidId("titans-main-theme"));
    CHECK(IsValidId("a1"));
    CHECK_FALSE(IsValidId(""));
    CHECK_FALSE(IsValidId("Verse"));
    CHECK_FALSE(IsValidId("verse_a"));
    CHECK_FALSE(IsValidId("-verse"));
    CHECK_FALSE(IsValidId("verse-"));
    CHECK_FALSE(IsValidId("verse--a"));
    CHECK_FALSE(IsValidId("verse a"));
}

TEST_CASE("IsValidSongRelativePath keeps paths inside the song folder") {
    CHECK(IsValidSongRelativePath("stems/verse-a/drums.ogg"));
    CHECK(IsValidSongRelativePath("mix.wav"));
    CHECK_FALSE(IsValidSongRelativePath(""));
    CHECK_FALSE(IsValidSongRelativePath("/abs/drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("../drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("stems/../../drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("./drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("stems//drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("stems/"));
    CHECK_FALSE(IsValidSongRelativePath("stems\\drums.ogg"));
    CHECK_FALSE(IsValidSongRelativePath("C:/drums.ogg"));
}

} // TEST_SUITE
