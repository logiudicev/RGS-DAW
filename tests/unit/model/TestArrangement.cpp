// Tempo, time signature, key, patterns, notes and playlist clips: timing,
// undo/redo of every edit, merging, and saving and loading.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

#include <cmath>
#include <functional>

using namespace rgsdaw::model;

namespace {

// Two channels (one with a take), the default pattern, nothing placed.
Project Base() {
    Project p;
    for (std::uint32_t id = 1; id <= 2; ++id) {
        Track t;
        t.id = id;
        t.name = "Ch " + std::to_string(id);
        t.color = static_cast<std::uint8_t>(id);
        p.tracks.push_back(t);
    }
    p.tracks[1].take = "takes/take-001.wav";
    p.nextTrackId = 3;
    return p;
}

// Applies an edit through an undo stack and checks undo and redo restore exactly.
void CheckUndoRedo(const Project& start, std::unique_ptr<Edit> edit, const char* what) {
    CAPTURE(what);
    REQUIRE(edit != nullptr);
    UndoStack undo(start);
    undo.Do(std::move(edit));
    const Project after = undo.Document();
    CHECK_FALSE(after == start);
    CHECK(undo.UndoDepth() == 1);
    undo.Undo();
    CHECK(undo.Document() == start);
    undo.Redo();
    CHECK(undo.Document() == after);
}

} // namespace

TEST_SUITE("model/Arrangement") {

TEST_CASE("beats, seconds and frames at several tempos") {
    CHECK(BeatsToSeconds(4, 120) == doctest::Approx(2.0));
    CHECK(BeatsToSeconds(4, 60) == doctest::Approx(4.0));
    CHECK(BeatsToSeconds(1, 140) == doctest::Approx(60.0 / 140.0));
    CHECK(SecondsToBeats(BeatsToSeconds(7.25, 93.5), 93.5) == doctest::Approx(7.25));
    CHECK(BeatsToFrames(4, 120, 48000) == 96000u);
    CHECK(BeatsToFrames(1, 90, 44100) == 29400u);
    CHECK(FramesToBeats(96000, 120, 48000) == doctest::Approx(4.0));
    CHECK(BarToBeats(1, {4, 4}) == 0.0);
    CHECK(BarToBeats(3, {4, 4}) == 8.0);
    CHECK(BarToBeats(3, {6, 8}) == 12.0);
}

TEST_CASE("clip timing follows the tempo") {
    Project p = Base();
    Clip c;
    c.startBeat = BarToBeats(5, p.timeSignature); // bar 5 = beat 16
    c.lengthBeats = 8;
    for (double tempo : {60.0, 90.0, 120.0, 128.0, 174.0}) {
        CAPTURE(tempo);
        p.tempo = tempo;
        CHECK(p.ClipStartSeconds(c) == doctest::Approx(16.0 * 60.0 / tempo));
        CHECK(p.ClipEndSeconds(c) == doctest::Approx(24.0 * 60.0 / tempo));
        CHECK(p.ClipStartFrame(c, 48000) == static_cast<std::uint64_t>(std::llround(16.0 * 60.0 / tempo * 48000)));
    }
    CHECK(p.PatternBeats(p.patterns[0]) == 4.0); // 16 steps = 4 beats
}

TEST_CASE("bars:beats:ticks and min:sec display") {
    CHECK(ToBarsBeatsTicks(0, {4, 4}) == BarsBeatsTicks{1, 1, 0});
    CHECK(ToBarsBeatsTicks(5.5, {4, 4}) == BarsBeatsTicks{2, 2, 48});
    CHECK(ToBarsBeatsTicks(6.999999, {4, 4}) == BarsBeatsTicks{2, 4, 0}); // rounds to a whole tick, not tick 96
    CHECK(ToBarsBeatsTicks(7.0, {6, 8}) == BarsBeatsTicks{2, 2, 0});
    CHECK(FormatBarsBeatsTicks({3, 2, 48}) == "3:2:048");
    CHECK(FormatMinutesSeconds(65.25) == "1:05.250");
    CHECK(FormatMinutesSeconds(0) == "0:00.000");
}

TEST_CASE("each edit undoes and redoes exactly") {
    Project base = Base();
    base.patterns[0].Ensure(1).steps[0] = true;
    base.patterns[0].Ensure(1).notes.push_back({61, 0, 2, 0.7f});
    Clip existing;
    existing.id = 1;
    existing.patternId = 1;
    base.clips.push_back(existing);
    base.nextClipId = 2;

    CheckUndoRedo(base, MakeSetTempo(base, 140), "tempo");
    CheckUndoRedo(base, MakeSetTimeSignature(base, {3, 4}), "time signature");
    CheckUndoRedo(base, MakeSetProjectKey(base, {4, Scale::PhrygianDominant}), "project key");
    CheckUndoRedo(base, MakeSetPatternKey(base, 1, MusicalKey{9, Scale::Dorian}), "pattern key");
    CheckUndoRedo(base, MakeAddPattern(base), "add pattern");
    CheckUndoRedo(base, MakeRenamePattern(base, 1, "Drums"), "rename pattern");
    CheckUndoRedo(base, MakeSetPatternLength(base, 1, 32), "pattern length");
    CheckUndoRedo(base, MakeToggleStep(base, 1, 2, 4), "toggle step");
    CheckUndoRedo(base, MakeAddNote(base, 1, 2, {64, 4, 1, 0.9f}), "add note");
    CheckUndoRedo(base, MakeRemoveNote(base, 1, 1, 0), "remove note");
    CheckUndoRedo(base, MakeMoveNote(base, 1, 1, 0, 65, 3), "move note");
    CheckUndoRedo(base, MakeSetNoteVelocity(base, 1, 1, 0, 0.2f), "note velocity");
    CheckUndoRedo(base, MakeFitNotesToScale(base, 1, 1, {0}), "fit to scale");
    Clip audio;
    audio.kind = ClipKind::Audio;
    audio.trackId = 2;
    audio.startBeat = 8;
    CheckUndoRedo(base, MakeAddClip(base, audio), "add audio clip");
    CheckUndoRedo(base, MakeMoveClip(base, 1, 3, 12), "move clip");
    CheckUndoRedo(base, MakeResizeClip(base, 1, 8), "resize clip");
    CheckUndoRedo(base, MakeRemoveClip(base, 1), "remove clip");
    CheckUndoRedo(base, MakeSetTrackColor(base, 1, 5), "track colour");
    CheckUndoRedo(base, MakeSetMasterGain(base, -3.0f), "master gain");
    CheckUndoRedo(base, MakeSetStep(base, 1, 1, 1, true), "set step");
    Project two = base;
    two.patterns.push_back({2, "P2", 1, 16, std::nullopt, {}});
    two.nextPatternId = 3;
    CheckUndoRedo(two, MakeRemovePattern(two, 2), "remove pattern");
}

TEST_CASE("edits that change nothing or are invalid return nothing") {
    const Project p = Base();
    CHECK(MakeSetTempo(p, 120) == nullptr); // already 120
    CHECK(MakeSetTimeSignature(p, {4, 3}) == nullptr);
    CHECK(MakeSetTimeSignature(p, {0, 4}) == nullptr);
    CHECK(MakeRemovePattern(p, 1) == nullptr); // the last pattern stays
    CHECK(MakeToggleStep(p, 1, 1, 16) == nullptr); // past the end
    CHECK(MakeToggleStep(p, 1, 99, 0) == nullptr); // no such channel
    CHECK(MakeAddNote(p, 1, 1, {128, 0, 1, 0.5f}) == nullptr);
    CHECK(MakeAddNote(p, 1, 1, {60, 0, 0, 0.5f}) == nullptr);
    Clip noTake;
    noTake.kind = ClipKind::Audio;
    noTake.trackId = 1; // channel 1 has no take
    CHECK(MakeAddClip(p, noTake) == nullptr);
    Clip badPattern;
    badPattern.patternId = 9;
    CHECK(MakeAddClip(p, badPattern) == nullptr);
    CHECK(MakeRenamePattern(p, 1, "") == nullptr);
    CHECK(MakeSetPatternLength(p, 1, 0) == nullptr);
}

TEST_CASE("tempo changes and clip drags merge into one undo step") {
    Project p = Base();
    Clip c;
    c.patternId = 1;
    UndoStack undo(p);
    undo.Do(MakeAddClip(undo.Document(), c));
    const Project placed = undo.Document();
    const std::uint32_t id = placed.clips[0].id;
    for (int i = 1; i <= 10; ++i) undo.Do(MakeMoveClip(undo.Document(), id, 0, i * 0.5), true);
    CHECK(undo.Document().clips[0].startBeat == 5.0);
    CHECK(undo.UndoDepth() == 2);
    undo.Undo();
    CHECK(undo.Document() == placed);
    for (double bpm : {121.0, 122.0, 123.5}) undo.Do(MakeSetTempo(undo.Document(), bpm), true);
    CHECK(undo.UndoDepth() == 2);
    CHECK(undo.Document().tempo == 123.5);
    undo.Undo();
    CHECK(undo.Document().tempo == 120.0);
}

TEST_CASE("painting steps across a drag is one undo step") {
    Project p = Base();
    UndoStack undo(p);
    for (std::uint32_t step = 0; step < 8; ++step) undo.Do(MakeSetStep(undo.Document(), 1, 1, step, true, "drag-1"), true);
    CHECK(undo.UndoDepth() == 1);
    for (std::uint32_t step = 0; step < 8; ++step) CHECK(undo.Document().patterns[0].StepOn(1, step));
    CHECK(MakeSetStep(undo.Document(), 1, 1, 3, true) == nullptr); // already on
    undo.Do(MakeSetStep(undo.Document(), 1, 1, 2, false, "drag-2"), true); // a new drag: new step
    CHECK(undo.UndoDepth() == 2);
    undo.Undo();
    undo.Undo();
    CHECK(undo.Document() == p);
}

TEST_CASE("toggling steps adds a channel's row and removes it when empty") {
    Project p = Base();
    auto on = MakeToggleStep(p, 1, 1, 3);
    on->Apply(p);
    CHECK(p.patterns[0].StepOn(1, 3));
    CHECK(p.patterns[0].channels.size() == 1);
    auto off = MakeToggleStep(p, 1, 1, 3);
    off->Apply(p);
    CHECK_FALSE(p.patterns[0].StepOn(1, 3));
    CHECK(p.patterns[0].channels.empty());
}

TEST_CASE("pattern key overrides the song key; fitting notes uses it") {
    Project p = Base();
    p.key = {0, Scale::Major};
    p.patterns[0].Ensure(1).notes = {{61, 0, 1, 0.8f}, {66, 1, 1, 0.8f}};
    CHECK(p.KeyFor(1) == MusicalKey{0, Scale::Major});
    p.patterns[0].key = MusicalKey{4, Scale::PhrygianDominant};
    CHECK(p.KeyFor(1).tonic == 4);
    auto fit = MakeFitNotesToScale(p, 1, 1, {0, 1});
    fit->Apply(p);
    CHECK(p.patterns[0].channels[0].notes[0].key == 62); // C# is halfway between C and D: ties go up
    CHECK(InScale(p.patterns[0].channels[0].notes[0].key, *p.patterns[0].key));
    CHECK(InScale(p.patterns[0].channels[0].notes[1].key, *p.patterns[0].key));
}

TEST_CASE("removing a channel takes its steps, notes and audio clips; undo brings them back") {
    Project p = Base();
    p.patterns[0].Ensure(2).steps[0] = true;
    Clip audio;
    audio.id = 1;
    audio.kind = ClipKind::Audio;
    audio.trackId = 2;
    p.clips.push_back(audio);
    p.nextClipId = 2;
    UndoStack undo(p);
    undo.Do(MakeRemoveTrack(undo.Document(), 2));
    CHECK(undo.Document().patterns[0].channels.empty());
    CHECK(undo.Document().clips.empty());
    undo.Undo();
    CHECK(undo.Document() == p);
}

TEST_CASE("removing a pattern removes its clips") {
    Project p = Base();
    p.patterns.push_back({2, "P2", 1, 16, std::nullopt, {}});
    p.nextPatternId = 3;
    Clip c;
    c.id = 1;
    c.patternId = 2;
    p.clips.push_back(c);
    p.nextClipId = 2;
    auto e = MakeRemovePattern(p, 2);
    e->Apply(p);
    CHECK(p.clips.empty());
    CHECK(p.patterns.size() == 1);
}

TEST_CASE("the whole arrangement saves and loads unchanged") {
    Project p = Base();
    p.name = "Round trip";
    p.tempo = 128.5;
    p.masterGainDb = -4.5f;
    p.timeSignature = {7, 8};
    p.key = {4, Scale::PhrygianDominant};
    p.patterns[0].lengthSteps = 32;
    PatternChannel& ch = p.patterns[0].Ensure(1);
    ch.steps[0] = ch.steps[5] = ch.steps[31] = true;
    ch.notes = {{64, 0, 2, 0.75f}, {68, 2.5, 0.5, 1.0f}};
    p.patterns.push_back({2, "Bass", 3, 16, MusicalKey{9, Scale::Dorian}, {}});
    p.nextPatternId = 3;
    Clip a;
    a.id = 1;
    a.lane = 0;
    a.startBeat = 0;
    a.lengthBeats = 8;
    a.patternId = 1;
    Clip b;
    b.id = 2;
    b.lane = 4;
    b.startBeat = 16.25;
    b.lengthBeats = 3.5;
    b.kind = ClipKind::Audio;
    b.trackId = 2;
    p.clips = {a, b};
    p.nextClipId = 3;
    const auto loaded = ParseProjectJson(WriteProjectJson(p));
    for (const auto& e : loaded.errors) MESSAGE(e.path << ": " << e.message);
    REQUIRE(loaded.project.has_value());
    CHECK(*loaded.project == p);
}

TEST_CASE("version 1 files still load, with the new fields at their defaults") {
    const char* v1 = R"({
      "schemaVersion": 1,
      "name": "Old song",
      "nextTrackId": 2,
      "tracks": [{"id": 1, "name": "Track 1", "source": "tone", "toneHz": 220, "gainDb": -6, "pan": 0, "muted": false}]
    })";
    const auto loaded = ParseProjectJson(v1);
    REQUIRE(loaded.project.has_value());
    CHECK(loaded.project->tempo == 120.0);
    CHECK(loaded.project->timeSignature == TimeSignature{4, 4});
    CHECK(loaded.project->key == MusicalKey{});
    CHECK(loaded.project->patterns.size() == 1);
    CHECK(loaded.project->clips.empty());
    CHECK(loaded.project->tracks[0].color == 0);
}

TEST_CASE("bad arrangement data is reported with its path") {
    Project p = Base();
    std::string text = WriteProjectJson(p);
    auto expectError = [](const std::string& json, const std::string& path) {
        const auto r = ParseProjectJson(json);
        CHECK_FALSE(r.project.has_value());
        bool found = false;
        for (const auto& e : r.errors) found = found || e.path == path;
        CAPTURE(path);
        CHECK(found);
    };
    auto replace = [&](std::string from, std::string to) {
        std::string t = text;
        const auto at = t.find(from);
        REQUIRE(at != std::string::npos);
        t.replace(at, from.size(), to);
        return t;
    };
    expectError(replace("\"tempo\": 120.0", "\"tempo\": 5"), "/tempo");
    expectError(replace("\"scale\": \"major\"", "\"scale\": \"whole-tone\""), "/key/scale");
    expectError(replace("\"tonic\": \"C\"", "\"tonic\": \"H\""), "/key/tonic");
    expectError(replace("\"beatUnit\": 4", "\"beatUnit\": 3"), "/timeSignature/beatUnit");
    expectError(replace("\"clips\": []", "\"clips\": [{\"id\": 1, \"lane\": 0, \"startBeat\": 0, \"lengthBeats\": 4, \"kind\": \"pattern\", \"pattern\": 7}]"),
                "/clips/0/pattern");
    expectError(replace("\"channels\": []", "\"channels\": [{\"track\": 1, \"steps\": \"x.\"}]"), "/patterns/0/channels/0/steps");
}

} // TEST_SUITE
