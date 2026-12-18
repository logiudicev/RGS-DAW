// Live notes from a MIDI keyboard: a built-in voice channel plays them (also
// while stopped) and lets them go on key up; an instrument gets the note
// events; held notes keep the engine out of idle.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 128;

// Remembers the note events it's given (in a fixed array: no allocation on
// the audio thread, which the realtime sanitizer checks).
class Recorder final : public InstrumentProcessor {
public:
    void Render(const NoteEvent* events, std::uint32_t count, float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < count && n < events_.size(); ++i) events_[n++] = events[i];
        std::fill(left, left + frames, 0.0f);
        std::fill(right, right + frames, 0.0f);
    }
    std::size_t size() const { return n; }
    const NoteEvent& operator[](std::size_t i) const { return events_[i]; }

private:
    std::array<NoteEvent, 64> events_{};
    std::size_t n = 0;
};

std::unique_ptr<RenderGraph> Graph(std::shared_ptr<Recorder> instrument = nullptr) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = kBlock;
    TrackNode voice;
    voice.id = 1;
    voice.source = SourceKind::TestTone;
    g->tracks.push_back(std::move(voice));
    if (instrument) {
        TrackNode inst;
        inst.id = 2;
        inst.instrument = instrument;
        g->tracks.push_back(std::move(inst));
    }
    g->Prepare();
    return g;
}

std::vector<float> Run(Engine& e, double seconds) {
    std::vector<float> out, l(kBlock), r(kBlock);
    while (out.size() < static_cast<std::size_t>(seconds * kRate)) {
        e.Process(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

double Rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return std::sqrt(sum / static_cast<double>(to - from));
}

int Crossings(const std::vector<float>& x, std::size_t from, std::size_t to) {
    int n = 0;
    for (std::size_t i = from + 1; i < to; ++i) {
        if ((x[i - 1] < 0.0f) != (x[i] < 0.0f)) ++n;
    }
    return n;
}

} // namespace

TEST_CASE("live notes: a built-in voice channel plays a key while stopped, at its pitch") {
    Engine e;
    e.SetGraph(Graph());
    Run(e, 0.1);
    REQUIRE(e.PlayLiveNote(1, 69, 0.8f, true)); // A4
    const auto held = Run(e, 0.5);
    CHECK(Rms(held, 2400, 24000) > 0.02);
    // 440 Hz: about 880 sign changes a second (plus a little from the 2nd harmonic).
    const double hz = Crossings(held, 4800, 4800 + 9600) / 2.0 / 0.2;
    CHECK(hz == doctest::Approx(440.0).epsilon(0.1));
    REQUIRE(e.PlayLiveNote(1, 69, 0.0f, false));
    const auto after = Run(e, 0.5);
    CHECK(Rms(after, 9600, 24000) == 0.0); // the release (a few tens of ms) is over
}

TEST_CASE("live notes: chords, and each key lets go on its own") {
    Engine e;
    e.SetGraph(Graph());
    e.PlayLiveNote(1, 60, 0.8f, true);
    e.PlayLiveNote(1, 64, 0.8f, true);
    e.PlayLiveNote(1, 67, 0.8f, true);
    const double chord = Rms(Run(e, 0.3), 2400, 14400);
    e.PlayLiveNote(1, 64, 0.0f, false);
    e.PlayLiveNote(1, 67, 0.0f, false);
    const auto one = Run(e, 0.4);
    const double single = Rms(one, 9600, 19200);
    CHECK(single > 0.01);         // C still held
    CHECK(single < chord * 0.8);  // but quieter than the chord
}

TEST_CASE("live notes: an instrument gets the note on and off") {
    auto rec = std::make_shared<Recorder>();
    Engine e;
    e.SetGraph(Graph(rec));
    Run(e, 0.05);
    e.PlayLiveNote(2, 62, 0.5f, true);
    Run(e, 0.05);
    e.PlayLiveNote(2, 62, 0.0f, false);
    Run(e, 0.05);
    REQUIRE(rec->size() == 2);
    CHECK((*rec)[0].kind == NoteEventKind::On);
    CHECK((*rec)[0].key == 62);
    CHECK((*rec)[0].velocity == doctest::Approx(0.5f));
    CHECK((*rec)[0].frame == 0);
    CHECK((*rec)[1].kind == NoteEventKind::Off);
    CHECK((*rec)[1].key == 62);
}

TEST_CASE("live notes: an unknown channel is ignored; held keys keep the engine awake") {
    auto rec = std::make_shared<Recorder>();
    Engine e;
    e.SetGraph(Graph(rec));
    e.PlayLiveNote(99, 60, 0.8f, true);
    CHECK(Rms(Run(e, 0.2), 0, 9600) == 0.0);

    Run(e, 1.2);
    REQUIRE(e.Idling());
    e.PlayLiveNote(2, 60, 0.8f, true); // the instrument makes no sound, but the key is down
    Run(e, 2.0);
    CHECK_FALSE(e.Idling());
    CHECK(rec->size() == 1);
    e.PlayLiveNote(2, 60, 0.0f, false);
    Run(e, 1.2);
    CHECK(e.Idling());
    CHECK(rec->size() == 2);
}
