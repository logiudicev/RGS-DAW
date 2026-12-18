// The arrangement as engine events: timing at several tempos, pattern
// repeats, slices, mutes and solo, audio regions, markers, pattern mode.

#include "SongSchedule.h"

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {

constexpr double kRate = 48000.0;

// One tone channel (id 1) and one input channel with a take (id 2).
// Pattern 1, 16 steps (4 beats): steps 0 and 8 on for channel 1, and a note
// (A4, step 4, 2 steps long, velocity 0.5).
model::Project Song(double tempo) {
    model::Project p;
    p.tempo = tempo;
    model::Track tone;
    tone.id = 1;
    tone.toneHz = 100.0f;
    model::Track vox;
    vox.id = 2;
    vox.source = model::TrackSource::Input;
    vox.take = "takes/take-001.wav";
    p.tracks = {tone, vox};
    p.nextTrackId = 3;
    model::PatternChannel& c = p.patterns.front().Ensure(1);
    c.steps.assign(16, false);
    c.steps[0] = c.steps[8] = true;
    c.notes = {{69, 4.0, 2.0, 0.5f}};
    return p;
}

model::Clip PatternClip(std::uint32_t id, std::uint32_t lane, double start, double length) {
    model::Clip c;
    c.id = id;
    c.lane = lane;
    c.startBeat = start;
    c.lengthBeats = length;
    c.patternId = 1;
    return c;
}

std::uint64_t Frames(double beats, double tempo) { return static_cast<std::uint64_t>(std::llround(beats * 60.0 / tempo * kRate)); }

} // namespace

TEST_SUITE("daw/SongSchedule") {

TEST_CASE("steps and notes land on the right frames at several tempos") {
    for (double tempo : {60.0, 120.0, 174.0}) {
        CAPTURE(tempo);
        model::Project p = Song(tempo);
        p.clips = {PatternClip(1, 0, 8.0, 4.0)}; // bar 3
        p.nextClipId = 2;
        const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 1);
        const auto& notes = s.tracks.at(1)->notes;
        REQUIRE(notes.size() == 3); // two steps and one note
        CHECK(notes[0].start == Frames(8.0, tempo));          // step 0
        CHECK(notes[0].end == Frames(8.25, tempo));           // a step long
        CHECK(notes[0].hz == 100.0f);                          // the channel's pitch
        CHECK(notes[1].start == Frames(9.0, tempo));          // the note, at step 4
        CHECK(notes[1].end == Frames(9.5, tempo));
        CHECK(notes[1].hz == doctest::Approx(440.0f));
        CHECK(notes[1].level == doctest::Approx(kVoiceLevel * 0.5f));
        CHECK(notes[2].start == Frames(10.0, tempo));         // step 8
        CHECK(s.tracks.at(1)->longestNote >= notes[1].end - notes[1].start);
        CHECK(s.tracks.at(2)->notes.empty());                 // an input channel has no voice
    }
}

TEST_CASE("a clip longer than its pattern repeats it; a sliced clip continues where it was cut") {
    model::Project p = Song(120.0);
    p.clips = {PatternClip(1, 0, 0.0, 8.0)}; // two repeats
    const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 1);
    CHECK(s.tracks.at(1)->notes.size() == 6);
    CHECK(s.tracks.at(1)->notes[3].start == Frames(4.0, 120.0)); // the repeat's step 0
    // The second half of a clip cut at beat 2: starts with step 8 (pattern beat 2) at transport beat 10.
    model::Project q = Song(120.0);
    model::Clip half = PatternClip(1, 0, 10.0, 2.0);
    half.offsetBeats = 2.0;
    q.clips = {half};
    const SongSchedule held1 = BuildSchedule(q, kRate, PlayMode::Song, 1);
    const auto& notes = held1.tracks.at(1)->notes;
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].start == Frames(10.0, 120.0));
    CHECK(notes[0].hz == 100.0f);
}

TEST_CASE("notes are cut at the clip's end, and notes starting after it are left out") {
    model::Project p = Song(120.0);
    p.clips = {PatternClip(1, 0, 0.0, 1.25)}; // ends a quarter beat into the A4 note
    const SongSchedule held2 = BuildSchedule(p, kRate, PlayMode::Song, 1);
    const auto& notes = held2.tracks.at(1)->notes;
    REQUIRE(notes.size() == 2); // step 0 and the note; step 8 is past the end
    CHECK(notes[1].end == Frames(1.25, 120.0));
}

TEST_CASE("muted clips, muted lanes and solo decide what is scheduled") {
    model::Project p = Song(120.0);
    p.clips = {PatternClip(1, 0, 0.0, 4.0), PatternClip(2, 1, 4.0, 4.0)};
    p.clips[0].muted = true;
    CHECK(BuildSchedule(p, kRate, PlayMode::Song, 1).tracks.at(1)->notes.size() == 3);
    p.clips[0].muted = false;
    p.lanes = {model::PlaylistLane{}, model::PlaylistLane{}};
    p.lanes[1].muted = true;
    CHECK(BuildSchedule(p, kRate, PlayMode::Song, 1).tracks.at(1)->notes.front().start == 0);
    CHECK(BuildSchedule(p, kRate, PlayMode::Song, 1).tracks.at(1)->notes.size() == 3);
    p.lanes[1].muted = false;
    p.lanes[1].solo = true;
    const SongSchedule held3 = BuildSchedule(p, kRate, PlayMode::Song, 1);
    const auto& soloed = held3.tracks.at(1)->notes;
    REQUIRE(soloed.size() == 3);
    CHECK(soloed.front().start == Frames(4.0, 120.0)); // only the soloed lane
}

TEST_CASE("audio clips become take regions, with the slice offset into the take") {
    model::Project p = Song(120.0);
    model::Clip a;
    a.id = 1;
    a.kind = model::ClipKind::Audio;
    a.trackId = 2;
    a.startBeat = 4.0;
    a.lengthBeats = 2.0;
    a.offsetBeats = 1.0;
    p.clips = {a};
    const SongSchedule held4 = BuildSchedule(p, kRate, PlayMode::Song, 1);
    const auto& audio = held4.tracks.at(2)->audio;
    REQUIRE(audio.size() == 1);
    CHECK(audio[0].start == Frames(4.0, 120.0));
    CHECK(audio[0].end == Frames(6.0, 120.0));
    CHECK(audio[0].sourceOffset == Frames(1.0, 120.0));
    CHECK(audio[0].source == 0); // the channel's newest take
}

TEST_CASE("comping: each audio region says which of the channel's takes it plays") {
    model::Project p = Song(120.0);
    const auto clip = [](std::uint32_t id, double start, std::optional<std::string> take) {
        model::Clip c;
        c.id = id;
        c.kind = model::ClipKind::Audio;
        c.trackId = 2;
        c.startBeat = start;
        c.lengthBeats = 1.0;
        c.take = std::move(take);
        return c;
    };
    // The channel's newest take is take-001; older takes b and a.
    p.clips = {clip(1, 0.0, "takes/take-b.wav"), clip(2, 1.0, std::nullopt), clip(3, 2.0, "takes/take-a.wav"),
               clip(4, 3.0, "takes/take-001.wav")};
    p.nextClipId = 5;
    REQUIRE(p.TakesOf(2) == std::vector<std::string>{"takes/take-001.wav", "takes/take-a.wav", "takes/take-b.wav"});
    const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 1);
    const auto& audio = s.tracks.at(2)->audio;
    REQUIRE(audio.size() == 4);
    CHECK(audio[0].source == 2); // take-b
    CHECK(audio[1].source == 0); // follows the newest
    CHECK(audio[2].source == 1); // take-a
    CHECK(audio[3].source == 0); // names the newest
}

TEST_CASE("song markers set start, end and loop; pattern mode loops the pattern") {
    model::Project p = Song(120.0);
    p.clips = {PatternClip(1, 0, 0.0, 4.0), PatternClip(2, 0, 12.0, 4.0)};
    SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 1);
    CHECK(s.startFrame == 0);
    CHECK(s.endFrame == Frames(16.0, 120.0)); // after the last clip
    CHECK_FALSE(s.loop);
    p.markers.startBeat = 4.0;
    p.markers.endBeat = 32.0;
    p.markers.loop = true;
    p.markers.loopStartBeat = 8.0;
    p.markers.loopEndBeat = 12.0;
    s = BuildSchedule(p, kRate, PlayMode::Song, 1);
    CHECK(s.startFrame == Frames(4.0, 120.0));
    CHECK(s.endFrame == Frames(32.0, 120.0));
    CHECK(s.loop);
    CHECK(s.loopStart == Frames(8.0, 120.0));
    CHECK(s.loopEnd == Frames(12.0, 120.0));

    const SongSchedule pat = BuildSchedule(p, kRate, PlayMode::Pattern, 1);
    CHECK(pat.loop);
    CHECK(pat.loopStart == 0);
    CHECK(pat.loopEnd == Frames(4.0, 120.0));
    CHECK(pat.tracks.at(1)->notes.size() == 3); // the pattern once; the engine loops it
}

TEST_CASE("frames and beats convert both ways") {
    const model::Project p = Song(150.0);
    CHECK(BeatToFrame(p, 2.5, kRate) == 48000);
    CHECK(FrameToBeat(p, 48000, kRate) == doctest::Approx(2.5));
    CHECK(BeatToFrame(p, -1.0, kRate) == 0);
    CHECK(NoteHz(69) == doctest::Approx(440.0f));
    CHECK(NoteHz(81) == doctest::Approx(880.0f));
}

TEST_CASE("notes carry key and velocity for instruments; an instrument makes even an input channel play notes") {
    model::Project p = Song(120.0);
    // Give the input channel an instrument and a note and a step.
    model::Track& vox = p.tracks[1];
    vox.instrument = model::PluginRef{"/p/synth.clap", "com.test.synth", "Synth"};
    model::PatternChannel& c = p.patterns.front().Ensure(2);
    c.steps.assign(16, false);
    c.steps[12] = true;
    c.notes = {{64, 0.0, 4.0, 0.3f}};
    const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Pattern, 1);
    const auto& tone = s.tracks.at(1)->notes;
    REQUIRE(tone.size() == 3);
    CHECK(tone[1].key == 69);
    CHECK(tone[1].velocity == doctest::Approx(0.5f));
    const auto& inst = s.tracks.at(2)->notes;
    REQUIRE(inst.size() == 2);
    CHECK(inst[0].key == 64);
    CHECK(inst[0].velocity == doctest::Approx(0.3f));
    CHECK(inst[0].end == Frames(1.0, 120.0));
    CHECK(inst[1].key == kStepKey); // a step plays MIDI 60 on an instrument
    CHECK(inst[1].start == Frames(3.0, 120.0));
    // An insert effect doesn't: the input channel stays without notes.
    vox.inserts.push_back({1, "", vox.instrument, {}, false});
    vox.instrument.reset();
    CHECK(BuildSchedule(p, kRate, PlayMode::Pattern, 1).tracks.at(2)->notes.empty());
}

TEST_CASE("swing: every second step later by up to a third of a step, times the channel's mix; notes stay put") {
    model::Project p = Song(120.0);
    model::PatternChannel& c = p.patterns.front().Ensure(1);
    c.steps.assign(16, false);
    c.steps[0] = c.steps[1] = c.steps[2] = c.steps[3] = true; // two straight 16ths, two offbeats
    p.clips = {PatternClip(1, 0, 0.0, 4.0)};
    p.nextClipId = 2;
    const double step = 0.25; // beats
    auto starts = [&](const model::Project& song) {
        const SongSchedule s = BuildSchedule(song, kRate, PlayMode::Song, 0);
        std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
        for (const audio::ScheduledNote& n : s.tracks.at(1)->notes) out.emplace_back(n.start, n.end);
        return out;
    };
    // Straight.
    auto straight = starts(p);
    REQUIRE(straight.size() == 5); // four steps and the note
    CHECK(straight[1].first == Frames(step, 120.0));
    // 100% swing: steps 1 and 3 a third of a step late, ending where the step does.
    p.swing = 1.0f;
    auto swung = starts(p);
    REQUIRE(swung.size() == 5);
    CHECK(swung[0].first == Frames(0.0, 120.0));
    CHECK(swung[1].first == Frames(step + step / 3.0, 120.0));
    CHECK(swung[1].second == Frames(2 * step, 120.0));
    CHECK(swung[2].first == Frames(2 * step, 120.0));
    CHECK(swung[3].first == Frames(3 * step + step / 3.0, 120.0));
    // The note (step 4, a piano roll note) isn't swung.
    CHECK(swung[4].first == Frames(4 * step, 120.0));
    // 50% swing, mix 50%: a quarter of the full delay.
    p.swing = 0.5f;
    p.tracks[0].swingMix = 0.5f;
    auto quarter = starts(p);
    CHECK(quarter[1].first == Frames(step + step / 12.0, 120.0));
    // Mix 0: straight whatever the swing.
    p.swing = 1.0f;
    p.tracks[0].swingMix = 0.0f;
    CHECK(starts(p) == straight);
}

} // TEST_SUITE
