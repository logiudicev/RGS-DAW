#pragma once
// Writes recordings to disk on its own thread.
//
// Start creates one RecordStream per armed track (handed to the graph, where
// the audio thread fills it) and opens a WAV file for each. A disk thread
// drains the streams into the files every few milliseconds, so the audio
// thread never touches the disk. Stop finishes the files and reports them.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/audio/WavFile.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace rgsdaw::audio {

struct TakeRequest {
    std::uint32_t trackId = 0;
    std::filesystem::path file;
    std::uint32_t channels = 1;
};

struct FinishedTake {
    std::uint32_t trackId = 0;
    std::filesystem::path file;
    std::uint64_t frames = 0;
    std::uint64_t droppedFrames = 0; // > 0 means the disk couldn't keep up
};

class Recorder {
public:
    Recorder() = default;
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // Ring size: 4 seconds of audio per channel, so a slow disk has time to catch up.
    // latencyFrames: the device's round-trip latency. That many frames are
    // dropped from the start of every take, which moves it earlier so it
    // lines up with the playback the performer heard.
    bool Start(const std::vector<TakeRequest>& takes, std::uint32_t sampleRate, std::string& error,
               std::uint32_t latencyFrames = 0);
    bool IsRecording() const noexcept { return running_.load(); }
    // The stream for a track while recording, to put into its TrackNode.
    std::shared_ptr<RecordStream> StreamFor(std::uint32_t trackId) const;
    // Call after the engine stopped recording. Drains what's left, closes the files.
    std::vector<FinishedTake> Stop();

private:
    struct Active {
        TakeRequest request;
        std::shared_ptr<RecordStream> stream;
        std::unique_ptr<WavWriter> writer;
        std::uint32_t skipRemaining = 0; // latency compensation still to drop
    };
    void DrainAll();

    std::vector<Active> active_;
    std::thread disk_;
    std::atomic<bool> running_{false};
    std::vector<float> bufferL_;
    std::vector<float> bufferR_;
};

} // namespace rgsdaw::audio
