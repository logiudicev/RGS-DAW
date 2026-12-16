// Routing, pan, channel picking, monitoring, input meters and recording.

#include "rgsdaw/audio/AudioDevice.h"
#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/audio/Recorder.h"
#include "rgsdaw/audio/WavFile.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;
namespace fs = std::filesystem;

namespace {

constexpr float kCentre = 0.70710678f;

// Two distinct test inputs: input 1 a ramp, input 2 a negative ramp at a
// different slope, so picking the wrong channel is obvious.
struct Inputs {
    std::vector<float> in1, in2;
    explicit Inputs(std::uint32_t frames, int block = 0) : in1(frames), in2(frames) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float t = static_cast<float>(block) * static_cast<float>(frames) + static_cast<float>(i);
            in1[i] = 0.001f * std::fmod(t, 400.0f);
            in2[i] = -0.0003f * std::fmod(t, 900.0f);
        }
    }
    const float* ptrs[2];
    const float* const* Get() {
        ptrs[0] = in1.data();
        ptrs[1] = in2.data();
        return ptrs;
    }
};

TrackNode InputTrack(bool stereo, std::uint32_t inLeft, std::uint32_t inRight = 1) {
    TrackNode t;
    t.id = 1;
    t.source = SourceKind::Input;
    t.stereo = stereo;
    t.inputLeft = inLeft;
    t.inputRight = inRight;
    t.monitor = true;
    return t;
}

std::unique_ptr<RenderGraph> Graph(TrackNode track) {
    auto g = std::make_unique<RenderGraph>();
    g->maxBlockFrames = 512;
    g->tracks.push_back(std::move(track));
    g->Prepare();
    return g;
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

} // namespace

TEST_SUITE("audio/Pan") {

TEST_CASE("mono pan: centre is equal on both speakers at -3 dB") {
    const PanGains c = MonoPanGains(0.0f);
    CHECK(c.left == doctest::Approx(kCentre));
    CHECK(c.right == doctest::Approx(kCentre));
    CHECK(c.left == c.right);
}

TEST_CASE("mono pan: hard left and hard right, constant power everywhere") {
    CHECK(MonoPanGains(-1.0f).left == doctest::Approx(1.0f));
    CHECK(MonoPanGains(-1.0f).right == doctest::Approx(0.0f).epsilon(1e-6));
    CHECK(MonoPanGains(1.0f).left == doctest::Approx(0.0f).epsilon(1e-6));
    CHECK(MonoPanGains(1.0f).right == doctest::Approx(1.0f));
    for (float p = -1.0f; p <= 1.0f; p += 0.125f) {
        const PanGains g = MonoPanGains(p);
        CHECK(static_cast<double>(g.left * g.left + g.right * g.right) == doctest::Approx(1.0));
    }
    CHECK(MonoPanGains(5.0f).right == doctest::Approx(1.0f)); // clamped
}

TEST_CASE("stereo balance: centre leaves both channels at unity") {
    CHECK(StereoBalanceGains(0.0f).left == 1.0f);
    CHECK(StereoBalanceGains(0.0f).right == 1.0f);
    CHECK(StereoBalanceGains(0.5f).left == doctest::Approx(0.5f));
    CHECK(StereoBalanceGains(0.5f).right == 1.0f);
    CHECK(StereoBalanceGains(-1.0f).right == 0.0f);
}

} // TEST_SUITE

TEST_SUITE("audio/Routing") {

TEST_CASE("a mono track on input 1 plays centred: identical on both speakers") {
    Engine engine;
    engine.SetGraph(Graph(InputTrack(false, 0)));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    bool equal = true;
    bool scaled = true;
    for (std::size_t i = 0; i < 256; ++i) {
        equal = equal && l[i] == r[i];
        scaled = scaled && Near(l[i], in.in1[i] * kCentre);
    }
    CHECK(equal);
    CHECK(scaled); // never only on the left
}

TEST_CASE("a mono track on input 2 takes input 2, not input 1") {
    Engine engine;
    engine.SetGraph(Graph(InputTrack(false, 1)));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    bool fromInput2 = true;
    for (std::size_t i = 0; i < 256; ++i) {
        fromInput2 = fromInput2 && Near(l[i], in.in2[i] * kCentre) && l[i] == r[i];
    }
    CHECK(fromInput2);
}

TEST_CASE("a stereo track sends input 1 left and input 2 right at unity") {
    Engine engine;
    engine.SetGraph(Graph(InputTrack(true, 0, 1)));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    bool ok = true;
    for (std::size_t i = 0; i < 256; ++i) {
        ok = ok && Near(l[i], in.in1[i]) && Near(r[i], in.in2[i]);
    }
    CHECK(ok);
}

TEST_CASE("pan moves a mono track; centre is the default") {
    TrackNode t = InputTrack(false, 0);
    CHECK(t.pan == 0.0f);
    t.pan = -1.0f;
    Engine engine;
    engine.SetGraph(Graph(t));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    CHECK(Near(l[200], in.in1[200]));
    CHECK(Near(r[200], 0.0f));
}

TEST_CASE("a channel the device doesn't have reads as silence") {
    Engine engine;
    engine.SetGraph(Graph(InputTrack(false, 1)));
    Inputs in(128);
    std::vector<float> l(128), r(128);
    engine.Process(in.Get(), 1, l.data(), r.data(), 128); // device with 1 input
    CHECK(l == std::vector<float>(128, 0.0f));
}

TEST_CASE("monitoring off: the input is not heard; on: heard even while stopped") {
    TrackNode t = InputTrack(false, 0);
    t.monitor = false;
    Engine engine;
    engine.SetGraph(Graph(t));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    CHECK(l == std::vector<float>(256, 0.0f));

    t.monitor = true;
    engine.SetGraph(Graph(t));
    CHECK_FALSE(engine.IsPlaying());
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    CHECK(Near(l[300 % 256], in.in1[300 % 256] * kCentre));
}

TEST_CASE("input meters show each input's peak, before and during recording") {
    Engine engine; // no graph at all: meters still work
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    CHECK(engine.InputChannelsSeen() == 2);
    CHECK(engine.ReadInputPeak(0) == doctest::Approx(0.255f));
    CHECK(engine.ReadInputPeak(1) == doctest::Approx(0.0765f));
    CHECK(engine.ReadInputPeak(0) == 0.0f); // reading resets it
    CHECK(engine.ReadInputPeak(99) == 0.0f);
}

} // TEST_SUITE

TEST_SUITE("audio/Recording") {

TEST_CASE("an armed mono track records exactly input 1, then plays the take back centred") {
    constexpr std::uint32_t kFrames = 256;
    constexpr int kBlocks = 20;
    auto stream = std::make_shared<RecordStream>(1, 48000);
    TrackNode t = InputTrack(false, 0);
    t.monitor = false;
    t.armed = true;
    t.record = stream;
    Engine engine;
    engine.SetGraph(Graph(t));
    engine.Record();

    std::vector<float> expected;
    std::vector<float> l(kFrames), r(kFrames);
    for (int b = 0; b < kBlocks; ++b) {
        Inputs in(kFrames, b);
        engine.Process(in.Get(), 2, l.data(), r.data(), kFrames);
        CHECK(l == std::vector<float>(kFrames, 0.0f)); // monitoring off: silent while recording
        expected.insert(expected.end(), in.in1.begin(), in.in1.end());
    }
    engine.Stop();
    REQUIRE(stream->left.AvailableToRead() == expected.size());
    std::vector<float> recorded(expected.size());
    stream->left.Read(recorded.data(), recorded.size());
    CHECK(recorded == expected);
    CHECK(stream->droppedFrames.load() == 0);

    // Playback: disarm, give the track its take, play from the start.
    auto clip = std::make_shared<Clip>();
    clip->left = recorded;
    t.armed = false;
    t.record = nullptr;
    t.take = clip;
    engine.SetGraph(Graph(t));
    engine.Play();
    std::vector<float> outL, outR;
    for (int b = 0; b < kBlocks; ++b) {
        Inputs silence(kFrames);
        std::fill(silence.in1.begin(), silence.in1.end(), 0.0f);
        engine.Process(silence.Get(), 2, l.data(), r.data(), kFrames);
        outL.insert(outL.end(), l.begin(), l.end());
        outR.insert(outR.end(), r.begin(), r.end());
    }
    CHECK(outL == outR); // centred: identical on both speakers
    bool sameAsTake = true;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        sameAsTake = sameAsTake && Near(outL[i], expected[i] * kCentre);
    }
    CHECK(sameAsTake); // in time with the transport, from sample 0
}

TEST_CASE("a stereo track records inputs 1 and 2 to its two channels") {
    auto stream = std::make_shared<RecordStream>(2, 48000);
    TrackNode t = InputTrack(true, 0, 1);
    t.armed = true;
    t.record = stream;
    Engine engine;
    engine.SetGraph(Graph(t));
    engine.Record();
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256);
    std::vector<float> recL(256), recR(256);
    REQUIRE(stream->left.Read(recL.data(), 256) == 256);
    REQUIRE(stream->right.Read(recR.data(), 256) == 256);
    CHECK(recL == in.in1);
    CHECK(recR == in.in2);
}

TEST_CASE("nothing is recorded unless the transport records and the track is armed") {
    auto stream = std::make_shared<RecordStream>(1, 48000);
    TrackNode t = InputTrack(false, 0);
    t.armed = true;
    t.record = stream;
    Engine engine;
    engine.SetGraph(Graph(t));
    Inputs in(256);
    std::vector<float> l(256), r(256);
    engine.Process(in.Get(), 2, l.data(), r.data(), 256); // stopped
    engine.Play();
    engine.Process(in.Get(), 2, l.data(), r.data(), 256); // playing, not recording
    CHECK(stream->left.AvailableToRead() == 0);
}

TEST_CASE("the recorder writes takes to WAV files that read back exactly") {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-recorder-test";
    fs::remove_all(dir);
    Recorder recorder;
    std::string error;
    REQUIRE(recorder.Start({{1, dir / "mono.wav", 1}, {2, dir / "stereo.wav", 2}}, 48000, error));
    auto mono = recorder.StreamFor(1);
    auto stereo = recorder.StreamFor(2);
    REQUIRE(mono);
    REQUIRE(stereo);
    std::vector<float> a(10000), b(10000);
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = std::sin(static_cast<float>(i) * 0.01f) * 0.5f;
        b[i] = -a[i];
    }
    mono->left.Write(a.data(), a.size());
    stereo->left.Write(a.data(), a.size());
    stereo->right.Write(b.data(), b.size());
    const auto finished = recorder.Stop();
    REQUIRE(finished.size() == 2);
    CHECK(finished[0].frames == a.size());
    CHECK(finished[1].frames == a.size());

    WavInfo info;
    auto monoClip = ReadWav(dir / "mono.wav", info, error);
    REQUIRE_MESSAGE(monoClip, error);
    CHECK(info.channels == 1);
    CHECK(info.sampleRate == 48000);
    CHECK(monoClip->IsMono());
    CHECK(monoClip->left == a);
    auto stereoClip = ReadWav(dir / "stereo.wav", info, error);
    REQUIRE(stereoClip);
    CHECK(info.channels == 2);
    CHECK(stereoClip->left == a);
    CHECK(stereoClip->right == b);
    fs::remove_all(dir);
}

TEST_CASE("latency compensation drops the round-trip latency from the start of each take") {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-latency-test";
    fs::remove_all(dir);
    Recorder recorder;
    std::string error;
    constexpr std::uint32_t kLatency = 1000;
    REQUIRE(recorder.Start({{1, dir / "take.wav", 1}}, 48000, error, kLatency));
    std::vector<float> samples(9000);
    for (std::size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<float>(i) / 9000.0f;
    // Written in small pieces, as the audio thread would, so the skip spans several writes.
    for (std::size_t at = 0; at < samples.size(); at += 128) {
        recorder.StreamFor(1)->left.Write(samples.data() + at, std::min<std::size_t>(128, samples.size() - at));
    }
    const auto finished = recorder.Stop();
    REQUIRE(finished.size() == 1);
    CHECK(finished[0].frames == samples.size() - kLatency);
    WavInfo info;
    auto clip = ReadWav(dir / "take.wav", info, error);
    REQUIRE(clip);
    REQUIRE(clip->Frames() == samples.size() - kLatency);
    CHECK(clip->left.front() == samples[kLatency]); // the take starts 1000 frames earlier
    CHECK(clip->left.back() == samples.back());
    fs::remove_all(dir);
}

TEST_CASE("16-bit integer WAV files are read too") {
    const fs::path file = fs::temp_directory_path() / "rgsdaw-16bit.wav";
    const std::uint8_t header[] = {'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
                                   1, 0, 1, 0, 0x80, 0xBB, 0, 0, 0, 0x77, 1, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 4, 0, 0, 0,
                                   0x00, 0x40, 0x00, 0xC0}; // +0.5, -0.5
    std::FILE* f = std::fopen(file.string().c_str(), "wb");
    std::fwrite(header, 1, sizeof(header), f);
    std::fclose(f);
    WavInfo info;
    std::string error;
    auto clip = ReadWav(file, info, error);
    REQUIRE_MESSAGE(clip, error);
    REQUIRE(clip->Frames() == 2);
    CHECK(clip->left[0] == 0.5f);
    CHECK(clip->left[1] == -0.5f);
    fs::remove(file);
}

} // TEST_SUITE

TEST_SUITE("audio/Devices") {

TEST_CASE("the M4 is recognised by its device names, and nothing else is") {
    CHECK(IsM4Name("M4"));
    CHECK(IsM4Name("MOTU M4"));
    CHECK(IsM4Name("M4 Pro"));
    CHECK(IsM4Name("motu-m4-usb"));
    CHECK(IsM4Name("alsa_input.usb-MOTU_M4_M4MA0123-00.pro-input-0"));
    CHECK_FALSE(IsM4Name("SM48 Mixer"));
    CHECK_FALSE(IsM4Name("HD-Audio Generic"));
    CHECK_FALSE(IsM4Name("system"));
}

TEST_CASE("the M4 is preferred when present, otherwise the first device") {
    std::vector<InputDevice> devices{{"system", "system", 2}, {"M4", "M4", 4}};
    CHECK(PreferredInputDevice(devices) == 1);
    devices.pop_back();
    CHECK(PreferredInputDevice(devices) == 0);
    CHECK(PreferredInputDevice({}) == -1);
}

} // TEST_SUITE
