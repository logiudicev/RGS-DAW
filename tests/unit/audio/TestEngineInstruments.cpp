// Instrument channels: the engine turns scheduled notes into note events at
// exact frames, and never leaves a note held (stop, loop wrap, seek, edits
// while playing, preview notes).

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;

struct Logged {
    std::uint64_t at; // transport-independent: frames since the instrument started
    NoteEventKind kind;
    int key;
    float velocity;
};

// Records every event with its absolute frame; outputs a constant so the
// channel is audible. The log is reserved up front: Render runs on the audio
// thread, where nothing may allocate (the realtime sanitizer checks).
class FakeInstrument final : public InstrumentProcessor {
public:
    FakeInstrument() { log.reserve(4096); }
    void Render(const NoteEvent* events, std::uint32_t count, float* left, float* right,
                std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < count && log.size() < log.capacity(); ++i) {
            log.push_back({rendered + events[i].frame, events[i].kind, events[i].key, events[i].velocity});
            if (i > 0) ordered = ordered && events[i - 1].frame <= events[i].frame;
            if (events[i].frame >= frames) inBlock = false;
        }
        for (std::uint32_t i = 0; i < frames; ++i) left[i] = right[i] = 0.25f;
        rendered += frames;
        ++blocks;
    }
    std::vector<Logged> log;
    std::uint64_t rendered = 0;
    int blocks = 0;
    bool ordered = true;
    bool inBlock = true;

    int Held() const {
        int held = 0;
        for (const Logged& l : log) held += l.kind == NoteEventKind::On ? 1 : -1;
        return held;
    }
    int Count(NoteEventKind kind) const {
        return static_cast<int>(std::count_if(log.begin(), log.end(), [&](const Logged& l) { return l.kind == kind; }));
    }
};

std::shared_ptr<TrackSchedule> Notes(std::vector<ScheduledNote> notes) {
    auto s = std::make_shared<TrackSchedule>();
    s->notes = std::move(notes);
    std::sort(s->notes.begin(), s->notes.end(), [](auto& a, auto& b) { return a.start < b.start; });
    for (const auto& n : s->notes) s->longestNote = std::max(s->longestNote, n.end - n.start + 2000);
    return s;
}

ScheduledNote N(std::uint64_t start, std::uint64_t end, std::uint8_t key, float velocity = 0.8f) {
    ScheduledNote n;
    n.start = start;
    n.end = end;
    n.key = key;
    n.velocity = velocity;
    return n;
}

std::unique_ptr<RenderGraph> Graph(std::shared_ptr<FakeInstrument> inst, std::shared_ptr<TrackSchedule> schedule,
                                   std::uint32_t trackId = 1) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = 256;
    g->sequenced = true;
    TrackNode t;
    t.id = trackId;
    t.schedule = std::move(schedule);
    t.instrument = std::move(inst);
    g->tracks.push_back(t);
    g->Prepare();
    return g;
}

float Run(Engine& e, std::size_t frames, std::uint32_t block = 128) {
    std::vector<float> l(block), r(block);
    float peak = 0.0f;
    for (std::size_t done = 0; done < frames; done += block) {
        e.Process(l.data(), r.data(), block);
        for (float v : l) peak = std::max(peak, v);
    }
    return peak;
}

} // namespace

TEST_SUITE("audio/Instruments") {

TEST_CASE("notes reach the instrument at their exact frames with key and velocity") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({N(1000, 3000, 64, 0.5f), N(3000, 5000, 67, 1.0f)})));
    e.Play();
    CHECK(Run(e, 8192) > 0.2f); // the instrument's output reaches Master
    REQUIRE(inst->log.size() == 4);
    CHECK(inst->log[0].at == 1000);
    CHECK(inst->log[0].kind == NoteEventKind::On);
    CHECK(inst->log[0].key == 64);
    CHECK(inst->log[0].velocity == doctest::Approx(0.5f));
    // At frame 3000 the first note's off comes before the second note's on.
    CHECK(inst->log[1].at == 3000);
    CHECK(inst->log[1].kind == NoteEventKind::Off);
    CHECK(inst->log[1].key == 64);
    CHECK(inst->log[2].at == 3000);
    CHECK(inst->log[2].kind == NoteEventKind::On);
    CHECK(inst->log[2].key == 67);
    CHECK(inst->log[3].at == 5000);
    CHECK(inst->ordered);
    CHECK(inst->inBlock);
}

TEST_CASE("the instrument keeps rendering while stopped, and stopping releases held notes") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({N(100, 100000, 60)})));
    Run(e, 1024); // stopped: rendered (for tails), no notes
    CHECK(inst->blocks == 8);
    CHECK(inst->log.empty());
    e.Play();
    Run(e, 2048);
    CHECK(inst->Held() == 1);
    e.Stop();
    Run(e, 256);
    CHECK(inst->Held() == 0);
    CHECK(inst->log.back().kind == NoteEventKind::Off);
    CHECK(inst->log.back().key == 60);
}

TEST_CASE("a loop wrap releases notes held across the loop end, then plays the loop's notes again") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    auto g = Graph(inst, Notes({N(0, 1000, 60), N(1500, 9000, 62)})); // the second note runs past the loop end
    g->loop = true;
    g->loopStart = 0;
    g->loopEnd = 2000;
    e.SetGraph(std::move(g));
    e.Play();
    Run(e, 6000, 125); // exactly three passes
    CHECK(inst->Count(NoteEventKind::On) == 6);
    CHECK(inst->Count(NoteEventKind::Off) == 5); // 60 ends in the loop; 62 is let go at each of the two wraps so far
    CHECK(inst->Held() == 1);
    e.Stop();
    Run(e, 125);
    CHECK(inst->Held() == 0);
    CHECK(inst->ordered);
}

TEST_CASE("seeking while playing releases what was held") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({N(0, 50000, 60)})));
    e.Play();
    Run(e, 1024);
    CHECK(inst->Held() == 1);
    e.Seek(30000); // inside the note, but its start is behind us: not retriggered
    Run(e, 1024);
    CHECK(inst->Held() == 0);
}

TEST_CASE("deleting a sounding note while playing releases it; untouched notes keep sounding") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({N(0, 50000, 60), N(0, 50000, 64)})));
    e.Play();
    Run(e, 1024);
    CHECK(inst->Held() == 2);
    e.SetGraph(Graph(inst, Notes({N(0, 50000, 64)}))); // 60 deleted
    Run(e, 512);
    CHECK(inst->Held() == 1);
    CHECK(inst->log.back().kind == NoteEventKind::Off);
    CHECK(inst->log.back().key == 60);
    e.Stop();
    Run(e, 256);
    CHECK(inst->Held() == 0);
}

TEST_CASE("a preview note for an instrument channel goes to the instrument, playing or not") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({}), 7));
    Run(e, 256);
    e.PreviewNote(7, 69, 0.6f, 440.0f, 0.2f, 0.01); // 480 frames
    Run(e, 2048);
    REQUIRE(inst->log.size() == 2);
    CHECK(inst->log[0].kind == NoteEventKind::On);
    CHECK(inst->log[0].key == 69);
    CHECK(inst->log[0].velocity == doctest::Approx(0.6f));
    CHECK(inst->log[1].kind == NoteEventKind::Off);
    CHECK(inst->log[1].at - inst->log[0].at == 480);

    // A new preview before the last one ended lets go of the last one first.
    e.PreviewNote(7, 60, 0.8f, 261.0f, 0.2f, 1.0);
    Run(e, 256);
    e.PreviewNote(7, 62, 0.8f, 293.0f, 0.2f, 1.0);
    Run(e, 256);
    CHECK(inst->Held() == 1);
    CHECK(inst->log.back().key == 62);
}

TEST_CASE("a preview for a channel without an instrument plays the built-in voice") {
    Engine e;
    auto inst = std::make_shared<FakeInstrument>();
    e.SetGraph(Graph(inst, Notes({}), 7));
    e.PreviewNote(99, 69, 0.6f, 440.0f, 0.2f, 0.05); // no such instrument channel
    Run(e, 1024);
    CHECK(inst->log.empty());
}

} // TEST_SUITE
