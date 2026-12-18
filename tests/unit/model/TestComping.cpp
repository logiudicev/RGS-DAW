// Takes and comping in the model: which take an audio clip plays, recording
// again without changing what older clips play, and saving clips' takes.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

#include <algorithm>

using namespace rgsdaw::model;

namespace {

constexpr const char* kTake1 = "takes/Vocal-1.wav";
constexpr const char* kTake2 = "takes/Vocal-2.wav";
constexpr const char* kTake3 = "takes/Vocal-3.wav";

// A vocal channel (id 1) and a tone channel (id 2), with one 4-beat pattern.
Project Base() {
    Project p;
    Track vocal;
    vocal.id = 1;
    vocal.name = "Vocal";
    vocal.source = TrackSource::Input;
    Track tone;
    tone.id = 2;
    tone.name = "Tone";
    p.tracks = {vocal, tone};
    p.nextTrackId = 3;
    Pattern pat;
    pat.id = 1;
    pat.name = "Pattern 1";
    p.patterns = {pat};
    return p;
}

Clip AudioClip(std::uint32_t lane, double start, double length) {
    Clip c;
    c.kind = ClipKind::Audio;
    c.trackId = 1;
    c.lane = lane;
    c.startBeat = start;
    c.lengthBeats = length;
    return c;
}

RecordedTake Recording(const char* file, std::vector<Clip> clips) {
    RecordedTake rt;
    rt.trackId = 1;
    rt.file = file;
    rt.clips = std::move(clips);
    return rt;
}

} // namespace

TEST_SUITE("model/Comping") {

TEST_CASE("a clip plays its own take, else its channel's newest take") {
    Project p = Base();
    Clip c = AudioClip(0, 0.0, 4.0);
    CHECK(p.TakeOf(c) == nullptr); // nothing recorded yet
    p.tracks[0].take = kTake2;
    REQUIRE(p.TakeOf(c) != nullptr);
    CHECK(*p.TakeOf(c) == kTake2);
    c.take = kTake1;
    CHECK(*p.TakeOf(c) == kTake1);
    Clip pattern;
    pattern.kind = ClipKind::Pattern;
    pattern.patternId = 1;
    CHECK(p.TakeOf(pattern) == nullptr);
}

TEST_CASE("a channel's takes: newest first, then the others its clips play, each once") {
    Project p = Base();
    p.tracks[0].take = kTake3;
    Clip a = AudioClip(0, 0.0, 4.0);
    a.take = kTake2;
    Clip b = AudioClip(1, 0.0, 4.0);
    b.take = kTake1;
    Clip c = AudioClip(2, 0.0, 4.0); // follows the newest
    Clip d = AudioClip(3, 4.0, 4.0);
    d.take = kTake2; // repeated
    p.clips = {a, b, c, d};
    CHECK(p.TakesOf(1) == std::vector<std::string>{kTake3, kTake1, kTake2});
    CHECK(p.TakesOf(2).empty());
}

TEST_CASE("recording again keeps every older clip on the take it played") {
    UndoStack undo(Base());
    undo.Do(MakeRecordTakes(undo.Document(), {Recording(kTake1, {AudioClip(0, 0.0, 8.0)})}));
    REQUIRE(undo.Document().clips.size() == 1);
    CHECK(undo.Document().clips[0].take == std::optional<std::string>(kTake1));
    CHECK(undo.Document().tracks[0].take == std::optional<std::string>(kTake1));

    // An older clip that followed the channel's newest take (a project from before comping).
    Project legacy = undo.Document();
    legacy.clips[0].take.reset();
    UndoStack undo2(legacy);
    undo2.Do(MakeRecordTakes(undo2.Document(), {Recording(kTake2, {AudioClip(1, 0.0, 8.0)})}));
    const Project& after = undo2.Document();
    REQUIRE(after.clips.size() == 2);
    CHECK(*after.TakeOf(after.clips[0]) == kTake1); // still the first take
    CHECK(*after.TakeOf(after.clips[1]) == kTake2);
    CHECK(after.tracks[0].take == std::optional<std::string>(kTake2));
    CHECK(after.TakesOf(1) == std::vector<std::string>{kTake2, kTake1});

    // One step: undo puts everything back, redo again.
    REQUIRE(undo2.CanUndo());
    undo2.Undo();
    CHECK(undo2.Document() == legacy);
    undo2.Redo();
    CHECK(undo2.Document() == after);
}

TEST_CASE("a recording with several passes places each as a clip of the same take") {
    UndoStack undo(Base());
    Clip pass1 = AudioClip(0, 0.0, 4.0);
    Clip pass2 = AudioClip(1, 0.0, 4.0);
    pass2.offsetBeats = 4.0;
    pass2.muted = true;
    undo.Do(MakeRecordTakes(undo.Document(), {Recording(kTake1, {pass1, pass2})}));
    const Project& p = undo.Document();
    REQUIRE(p.clips.size() == 2);
    CHECK(p.clips[0].id != p.clips[1].id);
    CHECK(p.clips[1].offsetBeats == 4.0);
    CHECK(p.clips[1].muted);
    for (const Clip& c : p.clips) CHECK(c.take == std::optional<std::string>(kTake1));
    CHECK(undo.UndoDepth() == 1);
}

TEST_CASE("a recording that names no known channel or a bad path changes nothing") {
    const Project p = Base();
    RecordedTake wrongTrack = Recording(kTake1, {AudioClip(0, 0.0, 4.0)});
    wrongTrack.trackId = 99;
    CHECK(MakeRecordTakes(p, {wrongTrack}) == nullptr);
    CHECK(MakeRecordTakes(p, {Recording("../outside.wav", {})}) == nullptr);
    CHECK(MakeRecordTakes(p, {}) == nullptr);
}

TEST_CASE("a clip with its own take can be placed and pasted even when the channel has none") {
    Project p = Base();
    Clip c = AudioClip(0, 0.0, 4.0);
    CHECK(MakeAddClip(p, c) == nullptr); // nothing to play
    c.take = kTake1;
    auto edit = MakeAddClip(p, c);
    REQUIRE(edit != nullptr);
    UndoStack undo(p);
    undo.Do(std::move(edit));
    REQUIRE(undo.Document().clips.size() == 1);
    CHECK(undo.Document().clips[0].take == std::optional<std::string>(kTake1));
    auto paste = MakePasteClips(undo.Document(), {undo.Document().clips[0]}, 8.0);
    REQUIRE(paste != nullptr);
}

namespace {
// What channel 1 plays at `beat`: (take file, beat within that take) of each
// unmuted clip covering it.
std::vector<std::pair<std::string, double>> PlayingAt(const Project& p, double beat) {
    std::vector<std::pair<std::string, double>> out;
    for (const Clip& c : p.clips) {
        if (c.kind != ClipKind::Audio || c.trackId != 1 || c.muted) continue;
        if (beat < c.startBeat || beat >= c.startBeat + c.lengthBeats) continue;
        out.emplace_back(*p.TakeOf(c), c.offsetBeats + (beat - c.startBeat));
    }
    return out;
}

// Three takes of an 8-beat phrase stacked on lanes 0-2, the newest (lane 2) playing.
Project ThreeTakes() {
    Project p = Base();
    const char* files[] = {kTake1, kTake2, kTake3};
    for (std::uint32_t i = 0; i < 3; ++i) {
        Clip c = AudioClip(i, 4.0, 8.0);
        c.id = p.nextClipId++;
        c.take = files[i];
        c.offsetBeats = 1.0; // the takes began a beat early
        c.muted = i < 2;
        p.clips.push_back(c);
    }
    p.tracks[0].take = kTake3;
    Clip tone; // another channel's clip, overlapping: never touched
    tone.kind = ClipKind::Pattern;
    tone.patternId = 1;
    tone.lane = 3;
    tone.startBeat = 4.0;
    tone.lengthBeats = 8.0;
    tone.id = p.nextClipId++;
    p.clips.push_back(tone);
    return p;
}
} // namespace

TEST_CASE("comping a phrase plays it from the chosen take, and only there") {
    const Project before = ThreeTakes();
    const std::uint32_t take1Clip = before.clips[0].id;
    UndoStack undo(before);
    undo.Do(MakeCompRange(before, take1Clip, 6.0, 9.0)); // beats 6-9 from take 1
    const Project& p = undo.Document();
    for (double beat = 4.0; beat < 12.0; beat += 0.25) {
        CAPTURE(beat);
        const auto playing = PlayingAt(p, beat);
        REQUIRE(playing.size() == 1); // exactly one take sounds at every point
        CHECK(playing[0].first == (beat >= 6.0 && beat < 9.0 ? kTake1 : kTake3));
        CHECK(playing[0].second == doctest::Approx(1.0 + beat - 4.0)); // the same moment of the performance
    }
    // The other channel's clip is as it was; the clip count grew by the cuts.
    CHECK(p.clips.back() == before.clips.back());
    // Take 1 cut into before / inside / after; takes 2 and 3 too (all overlap beats 6-9).
    CHECK(p.clips.size() == before.clips.size() + 6);
    std::vector<std::uint32_t> ids;
    for (const Clip& c : p.clips) ids.push_back(c.id);
    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end()); // ids unique
    // One step, exactly undone.
    undo.Undo();
    CHECK(undo.Document() == before);
}

TEST_CASE("comping again over part of an earlier comp takes over just that part") {
    UndoStack undo(ThreeTakes());
    undo.Do(MakeCompRange(undo.Document(), undo.Document().clips[0].id, 6.0, 10.0)); // take 1 for 6-10
    // Now take 2's piece inside 6-10 (muted) gets 8-9.
    std::uint32_t take2Inside = 0;
    for (const Clip& c : undo.Document().clips) {
        if (c.take == std::optional<std::string>(kTake2) && c.startBeat == 6.0) take2Inside = c.id;
    }
    REQUIRE(take2Inside != 0);
    undo.Do(MakeCompRange(undo.Document(), take2Inside, 8.0, 9.0));
    const Project& p = undo.Document();
    const auto at = [&](double beat) { return PlayingAt(p, beat); };
    REQUIRE(at(7.0).size() == 1);
    CHECK(at(7.0)[0].first == kTake1);
    REQUIRE(at(8.5).size() == 1);
    CHECK(at(8.5)[0].first == kTake2);
    REQUIRE(at(9.5).size() == 1);
    CHECK(at(9.5)[0].first == kTake1);
    REQUIRE(at(11.0).size() == 1);
    CHECK(at(11.0)[0].first == kTake3);
}

TEST_CASE("comping that changes nothing, misses the clip, or picks a pattern clip does nothing") {
    const Project p = ThreeTakes();
    CHECK(MakeCompRange(p, p.clips[0].id, 20.0, 24.0) == nullptr); // outside the clip
    CHECK(MakeCompRange(p, p.clips[0].id, 6.0, 6.0) == nullptr);   // empty range
    CHECK(MakeCompRange(p, p.clips.back().id, 6.0, 8.0) == nullptr); // pattern clip
    CHECK(MakeCompRange(p, 999, 6.0, 8.0) == nullptr);
    // The newest take over its whole clip: already the only one playing there.
    CHECK(MakeCompRange(p, p.clips[2].id, 4.0, 12.0) == nullptr);
}

TEST_CASE("clips' takes round-trip through project.json; a take outside the folder is reported") {
    Project p = Base();
    p.tracks[0].take = kTake2;
    Clip a = AudioClip(0, 0.0, 4.0);
    a.take = kTake1;
    a.id = 1;
    Clip b = AudioClip(1, 4.0, 4.0); // follows the newest
    b.id = 2;
    p.clips = {a, b};
    p.nextClipId = 3;
    const std::string json = WriteProjectJson(p);
    const auto loaded = ParseProjectJson(json);
    REQUIRE(loaded.Ok());
    CHECK(*loaded.project == p);
    CHECK(json.find(R"("take": "takes/Vocal-1.wav")") != std::string::npos);

    std::string bad = json;
    const auto at = bad.find(R"("take": "takes/Vocal-1.wav")");
    REQUIRE(at != std::string::npos);
    bad.replace(at, std::string(R"("take": "takes/Vocal-1.wav")").size(), R"("take": "../Vocal-1.wav")");
    const auto refused = ParseProjectJson(bad);
    CHECK_FALSE(refused.Ok());
    bool found = false;
    for (const ProjectError& e : refused.errors) found = found || e.path == "/clips/0/take";
    CHECK(found);
}

} // TEST_SUITE
