#include "rgsdaw/model/SongKeys.h"

#include <array>
#include <utility>

namespace rgsdaw::model {

namespace {

using songfile::KeyMode;

// One row per scale; both enums list them in the same musical order, but the
// table keeps the mapping explicit should either change.
constexpr std::array<std::pair<Scale, KeyMode>, kScaleCount> kModes{{
    {Scale::Major, KeyMode::Major},
    {Scale::NaturalMinor, KeyMode::Minor},
    {Scale::HarmonicMinor, KeyMode::HarmonicMinor},
    {Scale::MelodicMinor, KeyMode::MelodicMinor},
    {Scale::Dorian, KeyMode::Dorian},
    {Scale::Phrygian, KeyMode::Phrygian},
    {Scale::Lydian, KeyMode::Lydian},
    {Scale::Mixolydian, KeyMode::Mixolydian},
    {Scale::Locrian, KeyMode::Locrian},
    {Scale::MajorPentatonic, KeyMode::MajorPentatonic},
    {Scale::MinorPentatonic, KeyMode::MinorPentatonic},
    {Scale::Blues, KeyMode::Blues},
    {Scale::PhrygianDominant, KeyMode::PhrygianDominant},
    {Scale::Chromatic, KeyMode::Chromatic},
}};

} // namespace

songfile::MusicalKey ToSongKey(const MusicalKey& key) noexcept {
    songfile::MusicalKey out;
    out.tonic = static_cast<songfile::PitchClass>(((key.tonic % 12) + 12) % 12);
    for (const auto& [scale, mode] : kModes) {
        if (scale == key.scale) out.mode = mode;
    }
    return out;
}

MusicalKey FromSongKey(const songfile::MusicalKey& key) noexcept {
    MusicalKey out;
    out.tonic = static_cast<int>(key.tonic) % 12;
    for (const auto& [scale, mode] : kModes) {
        if (mode == key.mode) out.scale = scale;
    }
    return out;
}

songfile::MusicalKey SectionKeyForPattern(const Project& project, std::uint32_t patternId) noexcept {
    return ToSongKey(project.KeyFor(patternId));
}

} // namespace rgsdaw::model
