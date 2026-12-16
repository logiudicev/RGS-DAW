#pragma once
// In-memory form of a song manifest (song.json, schema version 1).
// One song per folder; every file path here is relative to that folder.
// The JSON shape is documented in schemas/song.schema.json.

#include "rgsdaw/songfile/Enums.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace rgsdaw::songfile {

// The newest schema version this code reads and writes.
inline constexpr int kCurrentSchemaVersion = 1;

// Distinct ID types so a section ID can't be passed where a song ID is meant.
// All IDs are kebab-case: lowercase letters and digits, single dashes between.
struct SongId {
    std::string value;
    auto operator<=>(const SongId&) const = default;
};

struct SectionId {
    std::string value;
    auto operator<=>(const SectionId&) const = default;
};

struct StemId {
    std::string value;
    auto operator<=>(const StemId&) const = default;
};

struct TimeSignature {
    std::uint8_t beatsPerBar = 4; // 1 to 32
    std::uint8_t beatUnit = 4;    // 1, 2, 4, 8, 16 or 32
    bool operator==(const TimeSignature&) const = default;
};

struct MusicalKey {
    PitchClass tonic = PitchClass::C;
    KeyMode mode = KeyMode::Major;
    bool operator==(const MusicalKey&) const = default;
};

// One audio file in a section, mixed through one of the fixed buses.
struct Stem {
    StemId id;
    StemBus bus = StemBus::Other;
    std::string file; // relative to the song folder, forward slashes
    bool operator==(const Stem&) const = default;
};

// Measured on import, used to level-match sections across songs.
struct Loudness {
    double integratedLufs = 0.0;
    double truePeakDbtp = 0.0;
    bool operator==(const Loudness&) const = default;
};

// A sung line that must play whole. Bars count from 0 within the section.
struct VocalPhrase {
    std::uint32_t startBar = 0;
    std::uint32_t barCount = 1;
    bool operator==(const VocalPhrase&) const = default;
};

// A section that owns its own audio.
struct SectionAudio {
    double tempoBpm = 120.0;
    TimeSignature timeSignature;
    std::optional<MusicalKey> key;   // optional: drives link mismatch warnings
    std::uint32_t barCount = 1;
    double tailSeconds = 0.0;        // reverb/delay tail rendered past the last bar
    std::vector<Stem> stems;         // at least one
    std::optional<Loudness> loudness;
    std::vector<VocalPhrase> vocalPhrases; // sorted, non-overlapping
    bool operator==(const SectionAudio&) const = default;
};

// A section that borrows another song's section by ID instead of holding files.
struct SectionLink {
    SongId song;
    SectionId section;
    bool operator==(const SectionLink&) const = default;
};

struct Section {
    SectionId id;
    SectionKind kind = SectionKind::Other;
    std::vector<std::string> tags; // free-form kebab-case labels for rules
    std::variant<SectionAudio, SectionLink> source;
    bool operator==(const Section&) const = default;
};

struct SongManifest {
    int schemaVersion = kCurrentSchemaVersion;
    SongId id;
    std::string title;
    std::uint32_t sampleRate = 48000;
    std::vector<Section> sections; // at least one, unique IDs
    bool operator==(const SongManifest&) const = default;
};

} // namespace rgsdaw::songfile
