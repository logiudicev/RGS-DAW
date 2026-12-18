#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
// The test tone is a mono source: centred, each speaker gets it at -3 dB.
constexpr double kCentre = 0.7071067811865476;

std::unique_ptr<RenderGraph> OneTrack(float hz, float level, float gain, bool muted,
                                      std::uint32_t maxBlock = 512) {
    auto graph = std::make_unique<RenderGraph>();
    graph->sampleRate = kRate;
    graph->maxBlockFrames = maxBlock;
    TrackNode track;
    track.id = 1;
    track.toneHz = hz;
    track.toneLevel = level;
    track.gain = gain;
    track.muted = muted;
    graph->tracks.push_back(track);
    graph->Prepare();
    return graph;
}

// Renders `blocks` blocks of `frames` and returns the left channel.
std::vector<float> Render(Engine& engine, int blocks, std::uint32_t frames) {
    std::vector<float> all;
    std::vector<float> left(frames);
    std::vector<float> right(frames);
    for (int b = 0; b < blocks; ++b) {
        engine.Process(left.data(), right.data(), frames);
        all.insert(all.end(), left.begin(), left.end());
        CHECK(left == right); // the tone is centred
    }
    return all;
}

float Peak(const std::vector<float>& samples, std::size_t from = 0) {
    float peak = 0.0f;
    for (std::size_t i = from; i < samples.size(); ++i) {
        peak = std::max(peak, std::fabs(samples[i]));
    }
    return peak;
}

int RisingZeroCrossings(const std::vector<float>& s) {
    int count = 0;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (s[i - 1] < 0.0f && s[i] >= 0.0f) ++count;
    }
    return count;
}

// Largest jump between neighbouring samples: a click shows up as a big jump.
float LargestStep(const std::vector<float>& s) {
    float largest = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) {
        largest = std::max(largest, std::fabs(s[i] - s[i - 1]));
    }
    return largest;
}

} // namespace

TEST_SUITE("audio/Engine") {

TEST_CASE("silent before any graph and while stopped") {
    Engine engine;
    engine.Play();
    CHECK(Peak(Render(engine, 4, 256)) == 0.0f);

    engine.Stop();
    engine.SetGraph(OneTrack(440, 0.5f, 1.0f, false));
    CHECK(Peak(Render(engine, 4, 256)) == 0.0f);
    CHECK(engine.BlocksProcessed() == 8);
}

TEST_CASE("plays a tone at the right pitch and level") {
    Engine engine;
    engine.SetGraph(OneTrack(440, 0.5f, 1.0f, false));
    engine.Play();
    const auto samples = Render(engine, 94, 512); // ~1 second
    CHECK(RisingZeroCrossings(samples) == doctest::Approx(440.0 * static_cast<double>(samples.size()) / kRate).epsilon(0.01));
    CHECK(static_cast<double>(Peak(samples)) == doctest::Approx(0.5 * kCentre).epsilon(0.01));
}

TEST_CASE("fader gain scales the output") {
    Engine engine;
    engine.SetGraph(OneTrack(440, 0.5f, 0.5f, false));
    engine.Play();
    CHECK(static_cast<double>(Peak(Render(engine, 20, 512))) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
}

TEST_CASE("track meters report each track's post-fader peak in its slot") {
    Engine engine;
    auto graph = OneTrack(440, 0.5f, 0.5f, false);
    graph->tracks[0].meterSlot = 3;
    TrackNode second = graph->tracks[0];
    second.id = 2;
    second.meterSlot = 7;
    second.muted = true;
    graph->tracks.push_back(second);
    graph->Prepare();
    engine.SetGraph(std::move(graph));
    engine.Play();
    Render(engine, 20, 512);
    const MeterReading m = engine.ReadTrackMeter(3);
    CHECK(static_cast<double>(m.peakLeft) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
    CHECK(static_cast<double>(m.peakRight) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
    CHECK(engine.ReadTrackMeter(3).peakLeft == 0.0f);   // reading resets it
    CHECK(engine.ReadTrackMeter(7).peakLeft == 0.0f);   // muted: silent after its ramp
    CHECK(engine.ReadTrackMeter(0).peakLeft == 0.0f);   // unused slot
    CHECK(engine.ReadTrackMeter(kMaxTrackMeters).peakLeft == 0.0f); // out of range is safe
    Render(engine, 2, 512);
    CHECK(engine.ReadTrackMeter(3).peakLeft > 0.0f);
}

TEST_CASE("master gain scales the whole mix and the master meter") {
    Engine engine;
    auto graph = OneTrack(440, 0.5f, 1.0f, false);
    graph->masterGain = 0.5f;
    engine.SetGraph(std::move(graph));
    engine.Play();
    const auto samples = Render(engine, 20, 512);
    CHECK(static_cast<double>(Peak(samples, 512)) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
    engine.ReadMeter();
    Render(engine, 2, 512);
    CHECK(static_cast<double>(engine.ReadMeter().peakLeft) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
}

TEST_CASE("mute ramps to silence without a click") {
    Engine engine;
    engine.SetGraph(OneTrack(220, 0.5f, 1.0f, false));
    engine.Play();
    auto before = Render(engine, 10, 256);
    engine.SetGraph(OneTrack(220, 0.5f, 1.0f, true));
    auto after = Render(engine, 10, 256);
    CHECK(Peak(after, 256) == 0.0f); // silent from the second block on
    before.insert(before.end(), after.begin(), after.end());
    // A 220 Hz sine at 0.5 never steps more than ~0.015 per sample.
    CHECK(LargestStep(before) < 0.02f);
}

TEST_CASE("swapping graphs keeps the tone continuous") {
    Engine engine;
    engine.SetGraph(OneTrack(220, 0.5f, 1.0f, false));
    engine.Play();
    std::vector<float> all = Render(engine, 5, 300);
    for (int i = 0; i < 20; ++i) {
        engine.SetGraph(OneTrack(220, 0.5f, i % 2 ? 1.0f : 0.8f, false));
        const auto more = Render(engine, 1, 300);
        all.insert(all.end(), more.begin(), more.end());
    }
    CHECK(LargestStep(all) < 0.02f);
}

TEST_CASE("device blocks longer than the graph's scratch are split") {
    Engine engine;
    engine.SetGraph(OneTrack(440, 0.5f, 1.0f, false, 64));
    engine.Play();
    const auto samples = Render(engine, 10, 1000);
    CHECK(static_cast<double>(Peak(samples)) == doctest::Approx(0.5 * kCentre).epsilon(0.01));
    CHECK(LargestStep(samples) < 0.05f);
}

TEST_CASE("old graphs are freed on the UI thread, including their inserts") {
    struct CountingInsert : InsertProcessor {
        int* alive;
        explicit CountingInsert(int* a) : alive(a) { ++*alive; }
        ~CountingInsert() override { --*alive; }
        void Process(float* l, float* r, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override {
            for (std::uint32_t i = 0; i < frames; ++i) {
                l[i] *= 0.5f;
                r[i] *= 0.5f;
            }
        }
    };
    int alive = 0;
    {
        Engine engine;
        auto graph = OneTrack(440, 0.5f, 1.0f, false);
        graph->tracks[0].inserts.push_back(std::make_shared<CountingInsert>(&alive));
        engine.SetGraph(std::move(graph));
        engine.Play();
        CHECK(static_cast<double>(Peak(Render(engine, 10, 256))) == doctest::Approx(0.25 * kCentre).epsilon(0.02));
        CHECK(alive == 1);

        engine.SetGraph(OneTrack(440, 0.5f, 1.0f, false)); // no insert
        Render(engine, 1, 256);                            // audio thread retires the old graph
        CHECK(alive == 1);                                 // not freed on the audio thread
        engine.CollectGarbage();                           // UI thread frees it
        CHECK(alive == 0);
    }
}

TEST_CASE("insert chains run in order on channels, buses (pre-fader) and Master (pre-volume)") {
    // Each insert notes the loudest sample it was given, the largest block,
    // and when it ran, then scales the signal.
    struct Probe : InsertProcessor {
        float scale;
        int* clock;
        float seenPeak = 0.0f;
        std::uint32_t largestBlock = 0;
        int ranAt = -1;
        Probe(float sc, int* c) : scale(sc), clock(c) {}
        void Process(float* l, float* r, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override {
            if (ranAt < 0) ranAt = (*clock)++;
            largestBlock = std::max(largestBlock, frames);
            for (std::uint32_t i = 0; i < frames; ++i) {
                seenPeak = std::max(seenPeak, std::fabs(l[i]));
                l[i] *= scale;
                r[i] *= scale;
            }
        }
    };
    int clock = 0;
    auto first = std::make_shared<Probe>(0.5f, &clock);
    auto second = std::make_shared<Probe>(0.5f, &clock);
    auto bus = std::make_shared<Probe>(1.0f, &clock);
    auto master = std::make_shared<Probe>(1.0f, &clock);

    Engine engine;
    auto graph = OneTrack(440, 0.8f, 1.0f, false, 256);
    graph->tracks[0].inserts = {first, second};
    graph->tracks[0].outputIndex = 0;
    BusNode b;
    b.id = 1;
    b.gain = 0.5f; // the bus fader comes after its inserts
    b.inserts = {bus};
    graph->buses.push_back(b);
    graph->masterGain = 0.5f; // Master's volume comes after its inserts
    graph->masterInserts = {master};
    graph->Prepare();
    engine.SetGraph(std::move(graph));
    engine.Play();
    const auto out = Render(engine, 20, 1000); // device blocks longer than the graph's 256

    CHECK(first->ranAt == 0);
    CHECK(second->ranAt == 1);
    CHECK(bus->ranAt == 2);
    CHECK(master->ranAt == 3);
    // The tone, then each 0.5: the second insert sees the first's output.
    CHECK(static_cast<double>(first->seenPeak) == doctest::Approx(0.8).epsilon(0.02));
    CHECK(static_cast<double>(second->seenPeak) == doctest::Approx(0.4).epsilon(0.02));
    // The bus insert hears the channel (panned centre), before the bus fader.
    CHECK(static_cast<double>(bus->seenPeak) == doctest::Approx(0.2 * kCentre).epsilon(0.02));
    // Master's insert hears the bus after its fader, before Master's volume.
    CHECK(static_cast<double>(master->seenPeak) == doctest::Approx(0.1 * kCentre).epsilon(0.02));
    CHECK(static_cast<double>(Peak(out, 4000)) == doctest::Approx(0.05 * kCentre).epsilon(0.03));
    // Effects are prepared for maxBlockFrames; they never get more.
    CHECK(master->largestBlock <= 256);
    CHECK(bus->largestBlock <= 256);
}

TEST_CASE("a silent channel keeps running its chain for the chain's tail, across graph swaps") {
    // An "echo" that rings for a fixed time: outputs 0.5 while it has heard
    // anything in the last `ring` frames, and reports that as its tail.
    struct Echo : InsertProcessor {
        std::uint32_t ring;
        std::uint32_t left = 0;
        std::uint64_t calls = 0;
        explicit Echo(std::uint32_t r) : ring(r) {}
        void Process(float* l, float* r, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override {
            ++calls;
            bool heard = false;
            for (std::uint32_t i = 0; i < frames; ++i) heard = heard || l[i] != 0.0f;
            if (heard) left = ring;
            for (std::uint32_t i = 0; i < frames; ++i) {
                const float v = left > 0 ? 0.5f : 0.0f;
                l[i] = v;
                r[i] = v;
                if (left > 0) --left;
            }
        }
        std::uint32_t TailFrames() const noexcept override { return ring; }
    };
    auto echo = std::make_shared<Echo>(1000);
    auto make = [&](bool playingTone) {
        auto graph = OneTrack(440, playingTone ? 0.5f : 0.0f, 1.0f, false, 256);
        graph->tracks[0].inserts = {echo};
        return graph;
    };
    Engine engine;
    engine.SetGraph(make(true));
    engine.Play();
    Render(engine, 4, 256); // the tone is heard: the echo rings
    engine.Stop();          // the source goes silent; the tail must still play
    const auto callsAtStop = echo->calls;
    // Halfway through the tail, a new graph (a knob turned after stopping).
    auto out = Render(engine, 2, 256);
    engine.SetGraph(make(true));
    const auto more = Render(engine, 6, 256);
    out.insert(out.end(), more.begin(), more.end());
    engine.CollectGarbage();
    CHECK(echo->calls > callsAtStop);              // still processed after the stop
    CHECK(Peak(std::vector<float>(out.begin(), out.begin() + 512)) > 0.1f); // the tail is heard
    CHECK(Peak(out, 1024 + 256) == 0.0f);         // and done after its 1000 frames (plus the block it ended in)
    const auto callsAfterTail = echo->calls;
    Render(engine, 4, 256);
    CHECK(echo->calls == callsAfterTail);         // then the channel sleeps again
}

TEST_CASE("auditions play into the mix while stopped, through Master's inserts") {
    struct Beep : InstrumentProcessor {
        void Render(const NoteEvent*, std::uint32_t, float* l, float* r, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override {
            for (std::uint32_t i = 0; i < frames; ++i) l[i] = r[i] = 0.25f;
        }
    };
    struct Half : InsertProcessor {
        void Process(float* l, float* r, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING override {
            for (std::uint32_t i = 0; i < frames; ++i) {
                l[i] *= 0.5f;
                r[i] *= 0.5f;
            }
        }
    };
    Engine engine;
    auto graph = OneTrack(440, 0.5f, 1.0f, false, 256);
    graph->auditions.push_back(std::make_shared<Beep>());
    graph->masterInserts.push_back(std::make_shared<Half>());
    engine.SetGraph(std::move(graph));
    const auto out = Render(engine, 4, 256); // not playing: only the audition sounds
    CHECK(static_cast<double>(Peak(out)) == doctest::Approx(0.125));
    CHECK(static_cast<double>(engine.ReadMeter().peakLeft) == doctest::Approx(0.125));
}

TEST_CASE("meter reports peaks and resets on read") {
    Engine engine;
    engine.SetGraph(OneTrack(440, 0.5f, 1.0f, false));
    engine.Play();
    Render(engine, 10, 256);
    const MeterReading first = engine.ReadMeter();
    CHECK(static_cast<double>(first.peakLeft) == doctest::Approx(0.5 * kCentre).epsilon(0.02));
    CHECK(first.peakRight == first.peakLeft);
    const MeterReading second = engine.ReadMeter();
    CHECK(second.peakLeft == 0.0f);
}

TEST_CASE("many graph updates without the UI collecting never lose the latest") {
    Engine engine;
    engine.Play();
    for (int i = 0; i < 200; ++i) {
        engine.SetGraph(OneTrack(440, 0.5f, i == 199 ? 0.25f : 1.0f, false));
        Render(engine, 1, 64);
    }
    engine.CollectGarbage();
    Render(engine, 20, 256);
    const auto samples = Render(engine, 10, 256);
    CHECK(static_cast<double>(Peak(samples)) == doctest::Approx(0.125 * kCentre).epsilon(0.02));
}

TEST_CASE("the output is copied for the loudness meter, in step and in order") {
    Engine engine;
    engine.SetGraph(OneTrack(440.0f, 0.5f, 1.0f, false));
    engine.Play();
    std::vector<float> outL, outR, l(256), r(256);
    for (int b = 0; b < 8; ++b) {
        engine.Process(l.data(), r.data(), 256);
        outL.insert(outL.end(), l.begin(), l.end());
        outR.insert(outR.end(), r.begin(), r.end());
    }
    std::vector<float> gotL(4096), gotR(4096);
    REQUIRE(engine.ReadOutput(gotL.data(), gotR.data(), 4096) == 2048);
    gotL.resize(2048);
    gotR.resize(2048);
    CHECK(gotL == outL);
    CHECK(gotR == outR);
    CHECK(engine.ReadOutput(gotL.data(), gotR.data(), 4096) == 0);
    // Nobody reading: it keeps what fits and drops the rest, never blocks.
    for (int b = 0; b < 400; ++b) engine.Process(l.data(), r.data(), 256);
    std::vector<float> all(1 << 17), allR(1 << 17);
    CHECK(engine.ReadOutput(all.data(), allR.data(), all.size()) == (1u << 16));
}

} // TEST_SUITE

#if defined(_WIN32) || defined(__APPLE__)
#include "rgsdaw/audio/AudioDevice.h"
#include <chrono>
#include <thread>

// The platform's own backend (WASAPI, CoreAudio): with a sound device it runs
// the engine block after block at the device's rate; without one (a CI
// machine) it fails with a clear message and nothing breaks.
TEST_CASE("the platform audio backend runs the engine, or says plainly why it can't") {
#if defined(_WIN32)
    auto device = rgsdaw::audio::CreateWasapiDevice();
#else
    auto device = rgsdaw::audio::CreateCoreAudioDevice();
#endif
    rgsdaw::audio::Engine engine;
    auto g = std::make_unique<rgsdaw::audio::RenderGraph>();
    g->sampleRate = 48000.0;
    g->maxBlockFrames = 4096;
    g->Prepare();
    engine.SetGraph(std::move(g));
    std::string error;
    if (!device->Start(engine, error)) {
        MESSAGE("no audio device here: " << error);
        CHECK_FALSE(error.empty());
        return;
    }
    MESSAGE(device->Name() << ": " << device->SampleRate() << " Hz, blocks of " << device->BlockFrames()
                           << ", input channels " << device->InputChannels() << ", round trip " << device->RoundTripLatencyFrames());
    CHECK(device->SampleRate() >= 8000.0);
    CHECK(device->BlockFrames() > 0);
    engine.Play(0);
    engine.PreviewNote(1000.0f, 0.5f, 0.4); // a 1 kHz note out of the device (a file sink when tested under Wine)
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const auto pos = engine.PositionFrames();
    device->Stop();
    CHECK(pos > static_cast<std::uint64_t>(device->SampleRate() * 0.3)); // the engine ran in real time
    device->MidiInputs();                                                 // listing MIDI inputs is safe
}
#endif
