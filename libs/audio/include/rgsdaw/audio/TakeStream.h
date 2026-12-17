#pragma once
// Takes streamed from disk (ADR 0005): a take's WAV file is read in chunks
// into memory on a disk thread, and the audio thread copies from the chunks
// that are loaded. The audio thread never touches the disk, never waits, and
// never allocates; a chunk that isn't loaded yet plays as silence and is
// counted as a miss.
//
// TakeStreamer is the disk thread. It keeps loaded, for every take the song
// uses: the start of every clip (so playing from a clip or wrapping a loop
// never waits), and the next few seconds from the transport, following
// loops. Chunks beyond a memory budget that nothing needs soon are freed.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/core/Realtime.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rgsdaw::audio {

class TakeStream {
public:
    static constexpr std::uint32_t kChunkFrames = 32768; // 0.68 s at 48 kHz

    // Reads the header only; nothing is loaded yet.
    static std::shared_ptr<TakeStream> Open(const std::filesystem::path& file, std::string& error);
    ~TakeStream();
    TakeStream(const TakeStream&) = delete;
    TakeStream& operator=(const TakeStream&) = delete;

    std::uint64_t Frames() const noexcept { return layout_.frames; }
    bool IsMono() const noexcept { return layout_.channels == 1; }
    std::uint32_t SampleRate() const noexcept { return layout_.sampleRate; }
    const std::filesystem::path& Path() const noexcept { return path_; }

    // Audio thread. Writes frames [from, from + n) to left/right (right gets
    // the left channel for a mono take). Frames past the end, or in chunks not
    // loaded, are silence; returns false if any were not loaded (a miss).
    bool Read(std::uint64_t from, std::uint32_t n, float* left, float* right) const noexcept RGSDAW_NONBLOCKING;

    // Disk side (any thread but the audio thread). Loads the chunks covering
    // [from, from + n); returns false if the file couldn't be read.
    bool Load(std::uint64_t from, std::uint64_t n);
    bool IsLoaded(std::uint64_t from, std::uint64_t n) const noexcept;
    // Frees one chunk, waiting for any Read in progress to finish first.
    void Evict(std::size_t chunk);
    std::size_t ChunkCount() const noexcept { return chunkCount_; }
    bool ChunkLoaded(std::size_t chunk) const noexcept;
    std::uint64_t ChunkBytes() const noexcept { return std::uint64_t{kChunkFrames} * Channels() * sizeof(float); }
    std::uint64_t LoadedBytes() const noexcept { return loadedChunks_.load() * ChunkBytes(); }

    // How many Reads found unloaded frames (disk too slow, or a jump the
    // streamer hadn't seen yet).
    std::uint64_t Misses() const noexcept { return misses_.load(std::memory_order_relaxed); }

    // Waveform for drawing: min/max pairs over the whole take (up to 2048),
    // read straight from the file once. Empty until computed.
    void ComputePeaks();
    bool PeaksReady() const noexcept { return peaksReady_.load(std::memory_order_acquire); }
    const std::vector<std::pair<float, float>>& Peaks() const noexcept { return peaks_; } // after PeaksReady

private:
    TakeStream() = default;
    std::uint32_t Channels() const noexcept { return layout_.channels > 1 ? 2u : 1u; }

    std::filesystem::path path_;
    WavLayout layout_;
    std::size_t chunkCount_ = 0;
    // Each chunk: kChunkFrames of the left channel, then (stereo) of the right.
    std::unique_ptr<std::atomic<float*>[]> chunks_;
    std::atomic<std::uint64_t> loadedChunks_{0};
    mutable std::atomic<int> readers_{0};
    mutable std::atomic<std::uint64_t> misses_{0};
    std::mutex loadMutex_; // one loader at a time per take
    std::vector<std::pair<float, float>> peaks_;
    std::atomic<bool> peaksReady_{false};
};

// What the streamer needs to know about one take the song plays.
struct StreamPlan {
    std::shared_ptr<TakeStream> stream;
    std::vector<ScheduledAudio> regions; // transport frames -> take frames
    // A track that plays its take from the start in time with the transport
    // (no clips): the take's frame is the transport's frame.
    bool followsTransport = false;
};

class TakeStreamer {
public:
    // `position` and `playing` are read on the disk thread (the engine's
    // transport); `onChange` is called there when peaks become ready.
    TakeStreamer(std::function<std::uint64_t()> position, std::function<bool()> playing,
                 std::function<void()> onChange = nullptr);
    ~TakeStreamer();
    TakeStreamer(const TakeStreamer&) = delete;
    TakeStreamer& operator=(const TakeStreamer&) = delete;

    // UI thread: what the song plays, and its loop.
    void SetPlan(std::vector<StreamPlan> plans, bool loop, std::uint64_t loopStart, std::uint64_t loopEnd);
    // UI thread: loads what playback from `position` needs right away, then
    // returns (waits at most timeoutMs). Call before starting the transport.
    bool Prime(std::uint64_t position, int timeoutMs = 2000);

    // Tuning (tests use small values): memory kept for streamed takes, how
    // far ahead of the transport to keep loaded, and how much of each clip's
    // start to keep loaded.
    void SetBudgetBytes(std::uint64_t bytes) { budget_.store(bytes); }
    void SetLookaheadFrames(std::uint64_t frames) { lookahead_.store(frames); }
    void SetHeadFrames(std::uint64_t frames) { head_.store(frames); }

    // Frames of take audio the streamer wants loaded at a transport position,
    // as (stream index, from, count) - for tests.
    struct Want {
        std::size_t plan;
        std::uint64_t from;
        std::uint64_t count;
        bool urgent; // in the window ahead of the transport
    };
    std::vector<Want> WantedAt(std::uint64_t position) const;

private:
    void Run();
    void Service(std::uint64_t position);

    std::function<std::uint64_t()> position_;
    std::function<bool()> playing_;
    std::function<void()> onChange_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<StreamPlan> plans_;
    bool loop_ = false;
    std::uint64_t loopStart_ = 0;
    std::uint64_t loopEnd_ = 0;
    std::atomic<std::uint64_t> budget_{256ull << 20}; // all streamed takes together
    std::atomic<std::uint64_t> lookahead_{48000 * 4};
    std::atomic<std::uint64_t> head_{48000 * 3 / 2};
    std::atomic<bool> quit_{false};
    bool pending_ = false; // under mutex_: SetPlan or Prime since the last pass
    std::thread thread_;
};

} // namespace rgsdaw::audio
