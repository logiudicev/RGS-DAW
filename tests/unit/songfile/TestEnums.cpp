#include "rgsdaw/songfile/Enums.h"

#include <doctest/doctest.h>

using namespace rgsdaw::songfile;

TEST_SUITE("songfile/Enums") {

TEST_CASE("every SectionKind round-trips through its JSON spelling") {
    for (int i = 0; i <= static_cast<int>(SectionKind::Other); ++i) {
        const auto value = static_cast<SectionKind>(i);
        CAPTURE(i);
        REQUIRE_FALSE(ToString(value).empty());
        CHECK(ParseSectionKind(ToString(value)) == value);
    }
    CHECK(ToString(SectionKind::PreChorus) == "pre-chorus");
}

TEST_CASE("every StemBus round-trips through its JSON spelling") {
    for (int i = 0; i <= static_cast<int>(StemBus::Other); ++i) {
        const auto value = static_cast<StemBus>(i);
        CAPTURE(i);
        REQUIRE_FALSE(ToString(value).empty());
        CHECK(ParseStemBus(ToString(value)) == value);
    }
}

TEST_CASE("every PitchClass round-trips and uses sharps") {
    for (int i = 0; i <= static_cast<int>(PitchClass::B); ++i) {
        const auto value = static_cast<PitchClass>(i);
        CAPTURE(i);
        REQUIRE_FALSE(ToString(value).empty());
        CHECK(ParsePitchClass(ToString(value)) == value);
    }
    CHECK(ToString(PitchClass::FSharp) == "F#");
    CHECK_FALSE(ParsePitchClass("Gb").has_value());
}

TEST_CASE("every KeyMode round-trips through its JSON spelling") {
    CHECK(ParseKeyMode(ToString(KeyMode::Major)) == KeyMode::Major);
    CHECK(ParseKeyMode(ToString(KeyMode::Minor)) == KeyMode::Minor);
}

TEST_CASE("parsing is exact and case-sensitive") {
    CHECK_FALSE(ParseSectionKind("Chorus").has_value());
    CHECK_FALSE(ParseSectionKind(" chorus").has_value());
    CHECK_FALSE(ParseSectionKind("").has_value());
    CHECK_FALSE(ParseStemBus("Drums").has_value());
    CHECK_FALSE(ParseKeyMode("Minor").has_value());
    CHECK_FALSE(ParsePitchClass("e").has_value());
}

} // TEST_SUITE
