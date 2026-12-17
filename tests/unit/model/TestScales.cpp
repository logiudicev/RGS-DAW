// Keys and scales: note sets, snapping, stepping and folding.

#include "rgsdaw/model/Scales.h"

#include <doctest/doctest.h>

#include <set>

using namespace rgsdaw::model;

TEST_SUITE("model/Scales") {

TEST_CASE("every scale has the right interval set") {
    CHECK(ScaleIntervals(Scale::Major) == std::vector<int>{0, 2, 4, 5, 7, 9, 11});
    CHECK(ScaleIntervals(Scale::NaturalMinor) == std::vector<int>{0, 2, 3, 5, 7, 8, 10});
    CHECK(ScaleIntervals(Scale::HarmonicMinor) == std::vector<int>{0, 2, 3, 5, 7, 8, 11});
    CHECK(ScaleIntervals(Scale::MelodicMinor) == std::vector<int>{0, 2, 3, 5, 7, 9, 11});
    CHECK(ScaleIntervals(Scale::Dorian) == std::vector<int>{0, 2, 3, 5, 7, 9, 10});
    CHECK(ScaleIntervals(Scale::Phrygian) == std::vector<int>{0, 1, 3, 5, 7, 8, 10});
    CHECK(ScaleIntervals(Scale::Lydian) == std::vector<int>{0, 2, 4, 6, 7, 9, 11});
    CHECK(ScaleIntervals(Scale::Mixolydian) == std::vector<int>{0, 2, 4, 5, 7, 9, 10});
    CHECK(ScaleIntervals(Scale::Locrian) == std::vector<int>{0, 1, 3, 5, 6, 8, 10});
    CHECK(ScaleIntervals(Scale::MajorPentatonic) == std::vector<int>{0, 2, 4, 7, 9});
    CHECK(ScaleIntervals(Scale::MinorPentatonic) == std::vector<int>{0, 3, 5, 7, 10});
    CHECK(ScaleIntervals(Scale::Blues) == std::vector<int>{0, 3, 5, 6, 7, 10});
    CHECK(ScaleIntervals(Scale::PhrygianDominant) == std::vector<int>{0, 1, 4, 5, 7, 8, 10});
    CHECK(ScaleIntervals(Scale::Chromatic).size() == 12);
}

TEST_CASE("note sets for every scale and every tonic are the intervals moved up to the tonic") {
    for (Scale sc : kAllScales) {
        const auto iv = ScaleIntervals(sc);
        for (int tonic = 0; tonic < 12; ++tonic) {
            CAPTURE(ScaleId(sc));
            CAPTURE(tonic);
            std::set<int> expected;
            for (int i : iv) expected.insert((tonic + i) % 12);
            const auto table = ScalePitchClasses({tonic, sc});
            for (int pc = 0; pc < 12; ++pc) {
                CHECK(table[static_cast<std::size_t>(pc)] == (expected.count(pc) == 1));
                // Same answer in every octave.
                for (int octave = 0; octave < 10; ++octave) {
                    const int note = octave * 12 + pc;
                    if (note <= 127) CHECK(InScale(note, {tonic, sc}) == (expected.count(pc) == 1));
                }
            }
            CHECK(IsRoot(12 * 4 + tonic, {tonic, sc}));
            CHECK(InScale(12 * 4 + tonic, {tonic, sc})); // the root is always in the scale
        }
    }
}

TEST_CASE("E phrygian dominant is E F G# A B C D") {
    const MusicalKey key{4, Scale::PhrygianDominant};
    std::vector<std::string_view> names;
    for (int n = 64; n < 76; ++n) {
        if (InScale(n, key)) names.push_back(PitchClassName(n));
    }
    CHECK(names == std::vector<std::string_view>{"E", "F", "G#", "A", "B", "C", "D"});
    CHECK(KeyLabel(key) == "E phrygian dominant");
}

TEST_CASE("ids and names round trip; old 'minor' reads as natural minor") {
    for (Scale sc : kAllScales) CHECK(ParseScaleId(ScaleId(sc)) == sc);
    CHECK(ParseScaleId("minor") == Scale::NaturalMinor);
    CHECK_FALSE(ParseScaleId("ionian-ish").has_value());
    CHECK(ScaleName(Scale::MinorPentatonic) == "Minor pentatonic");
}

TEST_CASE("snap goes to the nearest scale note, ties go up, and stays in range") {
    const MusicalKey cMajor{0, Scale::Major};
    CHECK(SnapToScale(60, cMajor) == 60); // C stays
    CHECK(SnapToScale(61, cMajor) == 62); // C#: C and D are equally near; up
    CHECK(SnapToScale(66, cMajor) == 67); // F# -> G (tie, up)
    const MusicalKey aMinPent{9, Scale::MinorPentatonic}; // A C D E G
    CHECK(SnapToScale(71, aMinPent) == 72); // B -> C (1 up vs 2 down)
    CHECK(SnapToScale(70, aMinPent) == 69); // A# -> A
    CHECK(SnapToScale(-5, cMajor) == 0);
    CHECK(SnapToScale(200, cMajor) == 127); // G9 is in C major
    for (Scale sc : kAllScales) {
        for (int tonic = 0; tonic < 12; ++tonic) {
            for (int n = 0; n <= 127; ++n) CHECK(InScale(SnapToScale(n, {tonic, sc}), {tonic, sc}));
        }
    }
}

TEST_CASE("stepping moves to the next scale note up or down") {
    const MusicalKey e{4, Scale::PhrygianDominant};
    CHECK(StepInScale(64, e, +1) == 65); // E -> F
    CHECK(StepInScale(65, e, +1) == 68); // F -> G#
    CHECK(StepInScale(68, e, -1) == 65);
    CHECK(StepInScale(127, e, +1) == 127); // nowhere to go
}

TEST_CASE("fold shows only scale rows, highest first") {
    const MusicalKey cMajor{0, Scale::Major};
    const auto rows = FoldedRows(cMajor, 60, 72);
    CHECK(rows == std::vector<int>{72, 71, 69, 67, 65, 64, 62, 60});
    CHECK(FoldedRows({0, Scale::Chromatic}).size() == 128);
    CHECK(FoldedRows({0, Scale::MajorPentatonic}, 0, 11).size() == 5);
    for (Scale sc : kAllScales) {
        const auto all = FoldedRows({7, sc});
        for (int n : all) CHECK(InScale(n, {7, sc}));
    }
}

} // TEST_SUITE
