// Takes streamed from disk: chunks load on the disk side, the audio side
// copies only what is loaded, and the streamer keeps ahead of the transport
// within a memory budget.

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/audio/TakeStream.h"
#include "rgsdaw/audio/WavFile.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

using namespace rgsdaw::audio;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

// Every frame has its own value, so a wrong or shifted frame shows up.
float L(std::uint64_t i) { return static_cast<float>(i % 100003) / 100003.0f; }
float R(std::uint64_t i) { return -L(i); }

fs::path WriteTake(const std::string& name, std::uint64_t frames, bool stereo = true) {
    const fs::path path = fs::temp_directory_path() / ("rgsdaw-stream-" + name + ".wav");
    WavWriter w;
    std::string error;
    REQUIRE(w.Open(path, 48000, stereo ? 2 : 1, error));
    std::vector<float> l(4096), r(4096);
    for (std::uint64_t at = 0; at < frames; at += l.size()) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(l.size(), frames - at));
        for (std::size_t i = 0; i < n; ++i) {
            l[i] = L(at + i);
            r[i] = R(at + i);
        }
        REQUIRE(w.Append(l.data(), stereo ? r.data() : nullptr, n));
    }
    REQUIRE(w.Close());
    return path;
}

std::shared_ptr<TakeStream> OpenTake(const fs::path& path) {
    std::string error;
    auto s = TakeStream::Open(path, error);
    REQUIRE_MESSAGE(s != nullptr, error);
    return s;
}

bool Matches(const std::vector<float>& l, const std::vector<float>& r, std::uint64_t from, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        if (l[i] != L(from + i) || r[i] != R(from + i)) return false;
    }
    return true;
}

template <class Pred>
bool WaitFor(Pred pred, std::chrono::milliseconds timeout) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

} // namespace

TEST_SUITE("audio/TakeStream") {

TEST_CASE("the header alone gives the take's layout; a recording cut short still opens") {
    const fs::path path = WriteTake("layout", 100000);
    WavLayout layout;
    std::string error;
    REQUIRE(ReadWavLayout(path, layout, error));
    CHECK(layout.frames == 100000);
    CHECK(layout.channels == 2);
    CHECK(layout.sampleRate == 48000);
    CHECK(layout.bits == 32);

    // Zero the data size, as a crash mid-recording leaves it: the frames on disk still count.
    std::FILE* f = std::fopen(path.string().c_str(), "r+b");
    REQUIRE(f != nullptr);
    std::fseek(f, static_cast<long>(layout.dataOffset - 4), SEEK_SET);
    const unsigned char zero[4] = {0, 0, 0, 0};
    std::fwrite(zero, 1, 4, f);
    std::fclose(f);
    WavLayout cut;
    REQUIRE(ReadWavLayout(path, cut, error));
    CHECK(cut.frames == 100000);
}

TEST_CASE("reads are exact once loaded, silent and counted as misses before, silent past the end") {
    auto s = OpenTake(WriteTake("read", TakeStream::kChunkFrames * 3 + 500));
    std::vector<float> l(1000), r(1000);
    const std::uint64_t at = TakeStream::kChunkFrames - 300; // across a chunk boundary
    CHECK_FALSE(s->Read(at, 1000, l.data(), r.data()));
    CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
    CHECK(s->Misses() == 1);

    REQUIRE(s->Load(at, 1000));
    CHECK(s->IsLoaded(at, 1000));
    CHECK(s->LoadedBytes() == 2 * s->ChunkBytes()); // just the two chunks it touches
    CHECK(s->Read(at, 1000, l.data(), r.data()));
    CHECK(Matches(l, r, at, 1000));
    CHECK(s->Misses() == 1);

    // The last frames, then past the end: silence, not a miss.
    const std::uint64_t end = s->Frames();
    REQUIRE(s->Load(end - 200, 200));
    CHECK(s->Read(end - 200, 1000, l.data(), r.data()));
    CHECK(Matches(l, r, end - 200, 200));
    CHECK(std::all_of(l.begin() + 200, l.end(), [](float v) { return v == 0.0f; }));
}

TEST_CASE("a mono take reads the same into both channels") {
    auto s = OpenTake(WriteTake("mono", 50000, false));
    CHECK(s->IsMono());
    REQUIRE(s->Load(0, 50000));
    std::vector<float> l(512), r(512);
    CHECK(s->Read(1234, 512, l.data(), r.data()));
    CHECK(l == r);
    CHECK(l[0] == L(1234));
}

TEST_CASE("a streamed clip renders exactly as the same take in memory, edge fades included") {
    const fs::path path = WriteTake("render", 200000);
    auto stream = OpenTake(path);
    REQUIRE(stream->Load(0, stream->Frames()));
    WavInfo info;
    std::string error;
    auto clip = ReadWav(path, info, error);
    REQUIRE(clip != nullptr);

    TrackSchedule sched;
    sched.audio = {{1000, 9000, 50000}, {9000, 30000, 120000}}; // two clips back to back, cut from the take
    std::vector<float> mL(512), mR(512), sL(512), sR(512), tL(512), tR(512);
    bool same = true;
    for (std::uint64_t pos = 0; pos < 32000; pos += 512) {
        Engine::RenderScheduledAudio(sched, *clip, 48000.0, pos, 512, mL.data(), mR.data());
        Engine::RenderScheduledStream(sched, *stream, 48000.0, pos, 512, sL.data(), sR.data(), tL.data(), tR.data());
        same = same && mL == sL && mR == sR;
    }
    CHECK(same);
    CHECK(stream->Misses() == 0);
}

TEST_CASE("comping: each region plays its own take, a missing take is silent, memory and stream agree") {
    // Take 0: every frame its own value (stereo). Take 1: a constant 0.5, mono.
    const fs::path first = WriteTake("comp-a", 100000);
    const fs::path second = fs::temp_directory_path() / "rgsdaw-stream-comp-b.wav";
    {
        WavWriter w;
        std::string error;
        REQUIRE(w.Open(second, 48000, 1, error));
        const std::vector<float> half(100000, 0.5f);
        REQUIRE(w.Append(half.data(), nullptr, half.size()));
        REQUIRE(w.Close());
    }
    WavInfo info;
    std::string error;
    auto clipA = ReadWav(first, info, error);
    auto clipB = ReadWav(second, info, error);
    REQUIRE(clipA != nullptr);
    REQUIRE(clipB != nullptr);
    auto streamA = OpenTake(first);
    auto streamB = OpenTake(second);
    REQUIRE(streamA->Load(0, streamA->Frames()));
    REQUIRE(streamB->Load(0, streamB->Frames()));

    // A phrase from take 0, then one from take 1, then one from a take that isn't there.
    TrackSchedule sched;
    sched.audio = {{0, 4096, 1000, 0}, {4096, 8192, 2000, 1}, {8192, 12288, 0, 7}};
    const Clip* clips[] = {clipA.get(), clipB.get()};
    const TakeStream* streams[] = {streamA.get(), streamB.get()};
    std::vector<float> mL(12288), mR(12288), sL(12288), sR(12288), tL(12288), tR(12288);
    CHECK(Engine::RenderScheduledAudio(sched, clips, 2, 48000.0, 0, 12288, mL.data(), mR.data()));
    CHECK(Engine::RenderScheduledStream(sched, streams, 2, 48000.0, 0, 12288, sL.data(), sR.data(), tL.data(), tR.data()));
    CHECK(mL == sL);
    CHECK(mR == sR);
    // Mid-region (past the 2 ms edge fades): the right take's samples.
    CHECK(mL[2000] == L(1000 + 2000));
    CHECK(mR[2000] == R(1000 + 2000));
    CHECK(mL[6000] == 0.5f);
    CHECK(mR[6000] == 0.5f); // mono take into both channels
    CHECK(std::all_of(mL.begin() + 8192, mL.end(), [](float v) { return v == 0.0f; }));

    // A null entry (a take that couldn't be opened) is silent too, not a crash.
    const Clip* withGap[] = {clipA.get(), nullptr};
    CHECK(Engine::RenderScheduledAudio(sched, withGap, 2, 48000.0, 0, 12288, mL.data(), mR.data()));
    CHECK(mL[6000] == 0.0f);
    CHECK(mL[2000] == L(3000));
}

TEST_CASE("chunks freed while another thread keeps reading never give wrong samples") {
    auto s = OpenTake(WriteTake("evict", TakeStream::kChunkFrames * 4));
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::atomic<int> reads{0};
    std::thread reader([&] {
        std::vector<float> l(256), r(256);
        std::uint64_t at = 0;
        while (!stop.load()) {
            s->Read(at, 256, l.data(), r.data());
            for (std::size_t i = 0; i < 256; ++i) {
                // Either the right frame or silence (not loaded) - never anything else.
                if (l[i] != 0.0f && l[i] != L(at + i)) wrong.fetch_add(1);
            }
            at = (at + 256 * 7) % (s->Frames() - 256);
            reads.fetch_add(1);
        }
    });
    for (int round = 0; round < 300; ++round) {
        REQUIRE(s->Load(0, s->Frames()));
        for (std::size_t c = 0; c < s->ChunkCount(); ++c) s->Evict(c);
    }
    stop.store(true);
    reader.join();
    CHECK(wrong.load() == 0);
    CHECK(reads.load() > 0);
    CHECK(s->LoadedBytes() == 0);
}

TEST_CASE("what the streamer wants: the window ahead (following the loop) first, then every clip's start") {
    auto s = OpenTake(WriteTake("plan", 480000));
    std::atomic<std::uint64_t> pos{0};
    TakeStreamer streamer([&] { return pos.load(); }, [] { return false; });
    streamer.SetLookaheadFrames(10000);
    streamer.SetHeadFrames(2000);
    StreamPlan plan;
    plan.stream = s;
    plan.regions = {{0, 48000, 100000}, {48000, 96000, 300000}};
    streamer.SetPlan({plan}, true, 40000, 52000);

    const auto wants = streamer.WantedAt(45000);
    // Window: 45000..52000 (loop end), then 40000..43000 after the wrap.
    REQUIRE(wants.size() >= 5);
    CHECK(wants[0].urgent);
    CHECK(wants[0].from == 100000 + 45000); // first clip, at the transport
    CHECK(wants[0].count == 3000);
    CHECK(wants[1].from == 300000);         // second clip, from its start (48000..52000)
    CHECK(wants[1].count == 4000);
    CHECK(wants[2].from == 100000 + 40000); // after the wrap
    CHECK(wants[2].count == 3000);
    CHECK_FALSE(wants[3].urgent);
    CHECK(wants[3].from == 100000);         // clip starts
    CHECK(wants[4].from == 300000);
    CHECK(wants[4].count == 2000);
}

TEST_CASE("a take many times the memory budget streams through in real time without a miss") {
    // 4 s of stereo (1.5 MB) through a budget of about two chunks.
    auto s = OpenTake(WriteTake("realtime", 48000 * 4));
    std::atomic<std::uint64_t> pos{0};
    std::atomic<bool> playing{false};
    TakeStreamer streamer([&] { return pos.load(); }, [&] { return playing.load(); });
    streamer.SetBudgetBytes(2 * s->ChunkBytes());
    streamer.SetLookaheadFrames(12000);
    streamer.SetHeadFrames(0);
    StreamPlan plan;
    plan.stream = s;
    plan.followsTransport = true;
    streamer.SetPlan({plan}, false, 0, 0);
    REQUIRE(streamer.Prime(0));

    playing.store(true);
    std::vector<float> l(256), r(256);
    bool exact = true;
    std::uint64_t maxLoaded = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t at = 0; at + 256 <= s->Frames(); at += 256) {
        // Like an audio device: each block is due at its time.
        std::this_thread::sleep_until(start + std::chrono::microseconds(at * 1000000 / 48000));
        pos.store(at);
        s->Read(at, 256, l.data(), r.data());
        exact = exact && Matches(l, r, at, 256);
        maxLoaded = std::max(maxLoaded, s->LoadedBytes());
    }
    CHECK(s->Misses() == 0);
    CHECK(exact);
    // The budget is kept to within what the window ahead needs.
    CHECK(maxLoaded <= 3 * s->ChunkBytes());
}

TEST_CASE("a loop wrap plays straight on: the loop start is kept loaded") {
    auto s = OpenTake(WriteTake("loop", 48000 * 3));
    std::atomic<std::uint64_t> pos{0};
    std::atomic<bool> playing{false};
    TakeStreamer streamer([&] { return pos.load(); }, [&] { return playing.load(); });
    streamer.SetLookaheadFrames(9600);
    StreamPlan plan;
    plan.stream = s;
    plan.regions = {{0, 48000 * 3, 0}};
    const std::uint64_t loopStart = 60000, loopEnd = 100000;
    streamer.SetPlan({plan}, true, loopStart, loopEnd);
    REQUIRE(streamer.Prime(loopStart));
    playing.store(true);
    std::vector<float> l(128), r(128);
    std::uint64_t at = loopStart;
    const auto start = std::chrono::steady_clock::now();
    for (int block = 0; block < 1200; ++block) { // three passes of the loop
        std::this_thread::sleep_until(start + std::chrono::microseconds(std::uint64_t(block) * 128 * 1000000 / 48000));
        pos.store(at);
        s->Read(at, 128, l.data(), r.data());
        at += 128;
        if (at >= loopEnd) at = loopStart + (at - loopEnd);
    }
    CHECK(s->Misses() == 0);
}

TEST_CASE("after Prime, playback can start at once with nothing missing") {
    auto s = OpenTake(WriteTake("prime", 48000 * 10));
    std::atomic<std::uint64_t> pos{0};
    TakeStreamer streamer([&] { return pos.load(); }, [] { return false; });
    StreamPlan plan;
    plan.stream = s;
    plan.regions = {{96000, 96000 + 48000 * 10, 0}};
    streamer.SetPlan({plan}, false, 0, 0);
    const std::uint64_t startAt = 96000 + 48000 * 6; // 6 s into the clip
    REQUIRE(streamer.Prime(startAt));
    std::vector<float> l(4800), r(4800);
    CHECK(s->Read(48000 * 6, 4800, l.data(), r.data())); // the first 100 ms
    CHECK(Matches(l, r, 48000 * 6, 4800));
}

TEST_CASE("the streamer computes each take's waveform once") {
    auto s = OpenTake(WriteTake("peaks", 48000));
    std::atomic<int> changes{0};
    TakeStreamer streamer([] { return std::uint64_t{0}; }, [] { return false; }, [&] { ++changes; });
    StreamPlan plan;
    plan.stream = s;
    streamer.SetPlan({plan}, false, 0, 0);
    REQUIRE(WaitFor([&] { return s->PeaksReady(); }, 5s));
    // The UI is told just after the peaks are published, from the disk thread.
    CHECK(WaitFor([&] { return changes.load() >= 1; }, 5s));
    REQUIRE(s->Peaks().size() == 2048);
    // The test signal averages L and -L to 0 in every bucket.
    CHECK(s->Peaks()[100].first == doctest::Approx(0.0f));
    CHECK(s->Peaks()[100].second == doctest::Approx(0.0f));
}

} // TEST_SUITE
