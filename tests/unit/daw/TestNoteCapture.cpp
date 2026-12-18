// Keys played while recording become pattern notes: placed relative to where
// recording began, wrapped by the pattern, lengths from press to release.

#include "NoteCapture.h"

#include <doctest/doctest.h>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {
constexpr double kRate = 48000.0;
// 120 BPM: a beat is 24000 frames, a step (a 16th) 6000.
audio::RecordedNote On(std::uint32_t track, int key, double step, float vel = 0.8f) {
    return {track, static_cast<std::uint8_t>(key), vel, true, static_cast<std::uint64_t>(step * 6000.0)};
}
audio::RecordedNote Off(std::uint32_t track, int key, double step) {
    return {track, static_cast<std::uint8_t>(key), 0.0f, false, static_cast<std::uint64_t>(step * 6000.0)};
}
model::Project Song() {
    model::Project p;
    p.tempo = 120.0;
    return p;
}
} // namespace

TEST_CASE("note capture: press to release is one note, at its step, with its velocity") {
    NoteCaptureSettings s;
    s.sampleRate = kRate;
    s.stopBeat = 4.0;
    const auto notes = NotesFromRecording({On(1, 60, 0, 0.5f), Off(1, 60, 2), On(1, 64, 4), Off(1, 64, 5.5)}, Song(), s);
    REQUIRE(notes.count(1) == 1);
    const auto& n = notes.at(1);
    REQUIRE(n.size() == 2);
    CHECK(n[0].key == 60);
    CHECK(n[0].start == doctest::Approx(0.0));
    CHECK(n[0].length == doctest::Approx(2.0));
    CHECK(n[0].velocity == doctest::Approx(0.5f));
    CHECK(n[1].key == 64);
    CHECK(n[1].start == doctest::Approx(4.0));
    CHECK(n[1].length == doctest::Approx(1.5));
}

TEST_CASE("note capture: overlapping keys (a chord) and several channels") {
    NoteCaptureSettings s;
    s.sampleRate = kRate;
    s.stopBeat = 4.0;
    const auto notes = NotesFromRecording({On(1, 60, 0), On(1, 64, 0), On(2, 36, 1), Off(1, 64, 1), Off(1, 60, 3), Off(2, 36, 2)}, Song(), s);
    REQUIRE(notes.at(1).size() == 2);
    CHECK(notes.at(1)[0].key == 64); // released first, so placed first
    CHECK(notes.at(1)[0].length == doctest::Approx(1.0));
    CHECK(notes.at(1)[1].length == doctest::Approx(3.0));
    REQUIRE(notes.at(2).size() == 1);
    CHECK(notes.at(2)[0].start == doctest::Approx(1.0));
}

TEST_CASE("note capture: song mode places notes from where recording began, wrapped by the pattern") {
    NoteCaptureSettings s;
    s.sampleRate = kRate;
    s.startBeat = 8.0; // step 32 of the song
    s.stopBeat = 16.0;
    s.patternSteps = 16.0;
    const auto notes = NotesFromRecording({On(1, 60, 33), Off(1, 60, 34), On(1, 62, 50), Off(1, 62, 51)}, Song(), s);
    const auto& n = notes.at(1);
    REQUIRE(n.size() == 2);
    CHECK(n[0].start == doctest::Approx(1.0));  // a step after recording began
    CHECK(n[1].start == doctest::Approx(2.0));  // step 18 of the take: wrapped into the 16-step pattern
}

TEST_CASE("note capture: a key held across the loop point keeps its whole length") {
    NoteCaptureSettings s;
    s.sampleRate = kRate;
    s.stopBeat = 4.0;
    s.loopBeats = 4.0; // a 16-step pattern looping
    const auto notes = NotesFromRecording({On(1, 60, 14), Off(1, 60, 2)}, Song(), s); // released after the jump back
    REQUIRE(notes.at(1).size() == 1);
    CHECK(notes.at(1)[0].start == doctest::Approx(14.0));
    CHECK(notes.at(1)[0].length == doctest::Approx(4.0));
}

TEST_CASE("note capture: a key still down when recording stops ends there; a tap is still a note") {
    NoteCaptureSettings s;
    s.sampleRate = kRate;
    s.stopBeat = 3.0; // step 12
    const auto notes = NotesFromRecording({On(1, 60, 8), On(1, 62, 4), Off(1, 62, 4)}, Song(), s);
    const auto& n = notes.at(1);
    REQUIRE(n.size() == 2);
    CHECK(n[0].key == 62);
    CHECK(n[0].length == doctest::Approx(0.05)); // released the same instant
    CHECK(n[1].key == 60);
    CHECK(n[1].length == doctest::Approx(4.0));  // held to the stop
}
