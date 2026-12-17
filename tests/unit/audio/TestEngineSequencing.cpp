// Sequenced playback: scheduled notes for the built-in voice, regions of a
// take, seeking, the loop region and the song end.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;

std::unique_ptr<RenderGraph> Sequenced(std::shared_ptr<TrackSchedule> schedule, std::shared_ptr<const Clip> take = {}) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = 256;
    g->sequenced = true;
    TrackNode t;
    t.id = 1;
    t.source = take ? SourceKind::Input : SourceKind::TestTone;
    t.take = std::move(take);
    t.schedule = std::move(schedule);
    g->tracks.push_back(t);
    g->Prepare();
    return g;
}

std::vector<float> Run(Engine& e, std::size_t frames, std::uint32_t block = 128) {
    std::vector<float> all, l(block), r(block);
    while (all.size() < frames) {
        e.Process(l.data(), r.data(), block);
        all.insert(all.end(), l.begin(), l.end());
    }
    all.resize(frames);
    return all;
}

float PeakIn(const std::vector<float>& s, std::size_t from, std::size_t to) {
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, s.size()); ++i) p = std::max(p, std::fabs(s[i]));
    return p;
}

std::shared_ptr<TrackSchedule> OneNote(std::uint64_t start, std::uint64_t end, float hz = 440.0f) {
    auto s = std::make_shared<TrackSchedule>();
    s->notes.push_back({start, end, hz, 0.5f});
    s->longestNote = end - start + static_cast<std::uint64_t>(kVoiceReleaseSeconds * kRate) + 1;
    return s;
}

} // namespace

TEST_SUITE("audio/Sequencing") {

TEST_CASE("a scheduled note sounds from its start to its end plus the release, and nowhere else") {
    Engine e;
    e.SetGraph(Sequenced(OneNote(4800, 9600)));
    e.Play();
    const auto out = Run(e, 20000);
    CHECK(PeakIn(out, 0, 4800) == 0.0f);         // silent before the note
    CHECK(PeakIn(out, 4900, 9500) > 0.1f);       // sounding
    const std::size_t releaseEnd = 9600 + static_cast<std::size_t>(kVoiceReleaseSeconds * kRate) + 1;
    CHECK(PeakIn(out, releaseEnd, 20000) == 0.0f); // silent after the release
    // No click at the start: the attack ramps up.
    float step = 0.0f;
    for (std::size_t i = 4801; i < 4900; ++i) step = std::max(step, std::fabs(out[i] - out[i - 1]));
    CHECK(step < 0.05f);
}

TEST_CASE("a sequenced tone track is silent with no notes and while stopped") {
    Engine e;
    e.SetGraph(Sequenced(std::make_shared<TrackSchedule>()));
    e.Play();
    CHECK(PeakIn(Run(e, 4800), 0, 4800) == 0.0f);
    Engine stopped;
    stopped.SetGraph(Sequenced(OneNote(0, 4800)));
    CHECK(PeakIn(Run(stopped, 4800), 0, 4800) == 0.0f);
}

TEST_CASE("an audio region plays the right part of the take, only inside the region") {
    auto take = std::make_shared<Clip>();
    take->left.resize(48000);
    for (std::size_t i = 0; i < take->left.size(); ++i) take->left[i] = static_cast<float>(i) / 48000.0f; // a ramp: value = position
    auto s = std::make_shared<TrackSchedule>();
    s->audio.push_back({1000, 3000, 24000}); // frames 1000-3000 play take frames 24000-26000
    Engine e;
    auto g = Sequenced(s, take);
    g->tracks[0].pan = -1.0f; // all left, full level: the left channel shows the take as it is
    e.SetGraph(std::move(g));
    e.Play();
    const auto out = Run(e, 4000);
    CHECK(PeakIn(out, 0, 1000) == 0.0f);
    CHECK(PeakIn(out, 3000, 4000) == 0.0f);
    // Mid-region, the take's value at its offset (mono at hard left: gain 1).
    CHECK(out[2000] == doctest::Approx(25000.0f / 48000.0f).epsilon(0.01));
}

TEST_CASE("play starts at the start marker; seek moves the playhead") {
    Engine e;
    auto g = Sequenced(OneNote(0, 100));
    g->startFrame = 9600;
    e.SetGraph(std::move(g));
    e.Play();
    Run(e, 128);
    CHECK(e.PositionFrames() == 9600 + 128);
    e.Seek(500);
    Run(e, 128);
    CHECK(e.PositionFrames() == 500 + 128);
    e.Stop();
    e.Seek(42); // works while stopped too
    Run(e, 128);
    CHECK(e.PositionFrames() == 42);
}

TEST_CASE("play from a frame starts the first block there") {
    Engine e;
    e.SetGraph(Sequenced(OneNote(0, 100)));
    e.Play(4800);
    Run(e, 128);
    CHECK(e.PositionFrames() == 4800 + 128);
}

TEST_CASE("the loop region wraps exactly at its end, mid-block") {
    Engine e;
    auto g = Sequenced(OneNote(1000, 1100));
    g->loop = true;
    g->loopStart = 1000;
    g->loopEnd = 4000; // 3000 frames: longer than the note and its 40 ms release
    g->startFrame = 1000;
    e.SetGraph(std::move(g));
    e.Play();
    const auto out = Run(e, 9088, 128); // 71 blocks, not aligned to the loop
    CHECK(e.PositionFrames() == 1000 + 9088 % 3000);
    // The note at the loop start sounds on every pass.
    CHECK(PeakIn(out, 0, 100) > 0.05f);
    CHECK(PeakIn(out, 3000, 3100) > 0.05f);
    CHECK(PeakIn(out, 6000, 6100) > 0.05f);
    CHECK(PeakIn(out, 2500, 3000) == 0.0f); // between passes: released and silent
}

TEST_CASE("without the loop, playback stops at the song end and goes back to the start") {
    Engine e;
    auto g = Sequenced(OneNote(0, 100));
    g->startFrame = 200;
    g->endFrame = 1000;
    e.SetGraph(std::move(g));
    e.Play();
    Run(e, 2000);
    CHECK_FALSE(e.IsPlaying());
    CHECK(e.PositionFrames() == 200);
}

TEST_CASE("swapping in a new graph mid-note doesn't click (the voice is stateless)") {
    Engine e;
    e.SetGraph(Sequenced(OneNote(0, 48000)));
    e.Play();
    auto out = Run(e, 4096);
    e.SetGraph(Sequenced(OneNote(0, 48000))); // an edit elsewhere rebuilt the graph
    const auto more = Run(e, 4096);
    out.insert(out.end(), more.begin(), more.end());
    float step = 0.0f;
    for (std::size_t i = 4000; i < 4200; ++i) step = std::max(step, std::fabs(out[i] - out[i - 1]));
    CHECK(step < 0.05f);
}

TEST_CASE("a preview note sounds while stopped, then ends after its length and release") {
    Engine e;
    e.SetGraph(Sequenced(std::make_shared<TrackSchedule>()));
    e.PreviewNote(440.0f, 0.5f, 0.05); // 2400 frames
    const auto out = Run(e, 9600);
    CHECK(PeakIn(out, 100, 2300) > 0.1f);
    const std::size_t end = 2400 + static_cast<std::size_t>(kVoiceReleaseSeconds * kRate) + 256;
    CHECK(PeakIn(out, end, 9600) == 0.0f);
    CHECK_FALSE(e.IsPlaying()); // previewing doesn't start the transport
    // A second preview starts fresh.
    e.PreviewNote(880.0f, 0.5f, 0.05);
    CHECK(PeakIn(Run(e, 1024), 100, 1024) > 0.1f);
}

TEST_CASE("an armed input track still records while sequenced") {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->sequenced = true;
    TrackNode t;
    t.id = 1;
    t.source = SourceKind::Input;
    t.armed = true;
    t.schedule = std::make_shared<TrackSchedule>();
    t.record = std::make_shared<RecordStream>(1, 1 << 14);
    auto rec = t.record;
    g->tracks.push_back(t);
    g->Prepare();
    Engine e;
    e.SetGraph(std::move(g));
    e.Record();
    std::vector<float> in(256, 0.5f), l(256), r(256);
    const float* inputs[1] = {in.data()};
    e.Process(inputs, 1, l.data(), r.data(), 256);
    std::vector<float> got(256);
    CHECK(rec->left.Read(got.data(), 256) == 256);
    CHECK(got[100] == 0.5f);
}

} // TEST_SUITE
