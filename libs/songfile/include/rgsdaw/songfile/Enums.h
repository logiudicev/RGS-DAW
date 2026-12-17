#pragma once
// Closed sets of values used in song.json. Each enum converts to and from its
// JSON spelling only here, at the file boundary; code uses the enums.

#include <optional>
#include <string_view>

namespace rgsdaw::songfile {

// What a section is, musically. Rules like "a breakdown never follows a
// breakdown" use this. Free-form labels go in Section::tags instead.
enum class SectionKind {
    Intro,
    Verse,
    PreChorus,
    Chorus,
    Bridge,
    Breakdown,
    Solo,
    Interlude,
    Outro,
    Other,
};

// The fixed mix buses every song uses, so stems from different songs agree.
enum class StemBus {
    Drums,
    Guitars,
    Bass,
    Leads,
    Vocals,
    Other,
};

// Key tonic, written with sharps in JSON ("C#", never "Db").
enum class PitchClass {
    C,
    CSharp,
    D,
    DSharp,
    E,
    F,
    FSharp,
    G,
    GSharp,
    A,
    ASharp,
    B,
};

// Scales a key can be in. Minor is natural minor and is written "minor", as
// files before these modes were added; "natural-minor" reads as Minor too.
enum class KeyMode {
    Major,
    Minor,
    HarmonicMinor,
    MelodicMinor,
    Dorian,
    Phrygian,
    Lydian,
    Mixolydian,
    Locrian,
    MajorPentatonic,
    MinorPentatonic,
    Blues,
    PhrygianDominant,
    Chromatic,
};

// JSON spelling of each value, e.g. SectionKind::PreChorus -> "pre-chorus".
std::string_view ToString(SectionKind value) noexcept;
std::string_view ToString(StemBus value) noexcept;
std::string_view ToString(PitchClass value) noexcept;
std::string_view ToString(KeyMode value) noexcept;

// Exact, case-sensitive match on the JSON spelling; nullopt if unknown.
std::optional<SectionKind> ParseSectionKind(std::string_view text) noexcept;
std::optional<StemBus> ParseStemBus(std::string_view text) noexcept;
std::optional<PitchClass> ParsePitchClass(std::string_view text) noexcept;
std::optional<KeyMode> ParseKeyMode(std::string_view text) noexcept;

} // namespace rgsdaw::songfile
