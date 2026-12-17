#include "rgsdaw/model/Scales.h"

#include <algorithm>
#include <string>

namespace rgsdaw::model {

namespace {
struct ScaleInfo {
    Scale scale;
    std::string_view id;
    std::string_view name;
    std::vector<int> intervals;
};

const std::vector<ScaleInfo>& Table() {
    static const std::vector<ScaleInfo> table{
        {Scale::Major, "major", "Major", {0, 2, 4, 5, 7, 9, 11}},
        {Scale::NaturalMinor, "natural-minor", "Natural minor", {0, 2, 3, 5, 7, 8, 10}},
        {Scale::HarmonicMinor, "harmonic-minor", "Harmonic minor", {0, 2, 3, 5, 7, 8, 11}},
        {Scale::MelodicMinor, "melodic-minor", "Melodic minor", {0, 2, 3, 5, 7, 9, 11}},
        {Scale::Dorian, "dorian", "Dorian", {0, 2, 3, 5, 7, 9, 10}},
        {Scale::Phrygian, "phrygian", "Phrygian", {0, 1, 3, 5, 7, 8, 10}},
        {Scale::Lydian, "lydian", "Lydian", {0, 2, 4, 6, 7, 9, 11}},
        {Scale::Mixolydian, "mixolydian", "Mixolydian", {0, 2, 4, 5, 7, 9, 10}},
        {Scale::Locrian, "locrian", "Locrian", {0, 1, 3, 5, 6, 8, 10}},
        {Scale::MajorPentatonic, "major-pentatonic", "Major pentatonic", {0, 2, 4, 7, 9}},
        {Scale::MinorPentatonic, "minor-pentatonic", "Minor pentatonic", {0, 3, 5, 7, 10}},
        {Scale::Blues, "blues", "Blues", {0, 3, 5, 6, 7, 10}},
        {Scale::PhrygianDominant, "phrygian-dominant", "Phrygian dominant", {0, 1, 4, 5, 7, 8, 10}},
        {Scale::Chromatic, "chromatic", "Chromatic", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
    };
    return table;
}

const ScaleInfo& Info(Scale s) {
    for (const ScaleInfo& i : Table()) {
        if (i.scale == s) return i;
    }
    return Table().front();
}

int PitchClass(int note) { return ((note % 12) + 12) % 12; }
} // namespace

std::vector<int> ScaleIntervals(Scale scale) { return Info(scale).intervals; }
std::string_view ScaleId(Scale scale) noexcept { return Info(scale).id; }
std::string_view ScaleName(Scale scale) noexcept { return Info(scale).name; }

std::optional<Scale> ParseScaleId(std::string_view id) noexcept {
    for (const ScaleInfo& i : Table()) {
        if (i.id == id) return i.scale;
    }
    if (id == "minor") return Scale::NaturalMinor; // older files
    return std::nullopt;
}

std::string_view PitchClassName(int pitchClass) noexcept {
    static constexpr std::string_view kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return kNames[PitchClass(pitchClass)];
}

std::string KeyLabel(const MusicalKey& key) {
    std::string name(ScaleName(key.scale));
    if (!name.empty()) name[0] = static_cast<char>(name[0] - 'A' + 'a');
    return std::string(PitchClassName(key.tonic)) + " " + name;
}

std::array<bool, 12> ScalePitchClasses(const MusicalKey& key) {
    std::array<bool, 12> in{};
    for (int i : Info(key.scale).intervals) in[static_cast<std::size_t>(PitchClass(key.tonic + i))] = true;
    return in;
}

bool InScale(int midiNote, const MusicalKey& key) {
    return ScalePitchClasses(key)[static_cast<std::size_t>(PitchClass(midiNote))];
}

bool IsRoot(int midiNote, const MusicalKey& key) { return PitchClass(midiNote) == PitchClass(key.tonic); }

int SnapToScale(int midiNote, const MusicalKey& key) {
    const int n = std::clamp(midiNote, 0, 127);
    for (int d = 0; d <= 6; ++d) {
        if (n + d <= 127 && InScale(n + d, key)) return n + d; // ties go up
        if (n - d >= 0 && InScale(n - d, key)) return n - d;
    }
    return n;
}

int StepInScale(int midiNote, const MusicalKey& key, int direction) {
    const int dir = direction >= 0 ? 1 : -1;
    for (int n = midiNote + dir; n >= 0 && n <= 127; n += dir) {
        if (InScale(n, key)) return n;
    }
    return std::clamp(midiNote, 0, 127);
}

std::vector<int> FoldedRows(const MusicalKey& key, int lo, int hi) {
    std::vector<int> rows;
    for (int n = std::min(hi, 127); n >= std::max(lo, 0); --n) {
        if (InScale(n, key)) rows.push_back(n);
    }
    return rows;
}

} // namespace rgsdaw::model
