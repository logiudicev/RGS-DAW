#pragma once
// Musical keys and scales: which notes belong, snapping a note onto the
// scale, and the rows a folded piano roll shows.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::model {

enum class Scale : std::uint8_t {
    Major,
    NaturalMinor,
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
inline constexpr std::size_t kScaleCount = 14;
inline constexpr std::array<Scale, kScaleCount> kAllScales{
    Scale::Major, Scale::NaturalMinor, Scale::HarmonicMinor, Scale::MelodicMinor, Scale::Dorian,
    Scale::Phrygian, Scale::Lydian, Scale::Mixolydian, Scale::Locrian, Scale::MajorPentatonic,
    Scale::MinorPentatonic, Scale::Blues, Scale::PhrygianDominant, Scale::Chromatic};

struct MusicalKey {
    int tonic = 0;               // pitch class: 0 = C, 1 = C#, ... 11 = B
    Scale scale = Scale::Major;
    bool operator==(const MusicalKey&) const = default;
};

// Semitones above the tonic, ascending, starting with 0.
std::vector<int> ScaleIntervals(Scale scale);
// "major", "natural-minor", ..., as saved in files.
std::string_view ScaleId(Scale scale) noexcept;
// "Major", "Natural minor", ..., for menus.
std::string_view ScaleName(Scale scale) noexcept;
std::optional<Scale> ParseScaleId(std::string_view id) noexcept;
// "C", "C#", ... "B".
std::string_view PitchClassName(int pitchClass) noexcept;
// "E phrygian dominant"
std::string KeyLabel(const MusicalKey& key);

// The 12-entry membership table for a key (index = pitch class).
std::array<bool, 12> ScalePitchClasses(const MusicalKey& key);
bool InScale(int midiNote, const MusicalKey& key);
bool IsRoot(int midiNote, const MusicalKey& key);
// The nearest scale note; ties go up. Stays within 0..127.
int SnapToScale(int midiNote, const MusicalKey& key);
// The next scale note strictly above (+1) or below (-1), within 0..127.
int StepInScale(int midiNote, const MusicalKey& key, int direction);
// Rows a folded piano roll shows, highest first, for notes lo..hi.
std::vector<int> FoldedRows(const MusicalKey& key, int lo = 0, int hi = 127);

} // namespace rgsdaw::model
