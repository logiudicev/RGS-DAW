#pragma once
// The audio engine: renders the current RenderGraph into the device's output.
//
// Threads:
//   UI thread    - SetGraph, CollectGarbage, transport, meters
//   audio thread - Process (called by the device for every block)
// The two sides share only lock-free queues and atomics.
//
// Live input is always routed: input meters update and monitored tracks are
// heard even while the transport is stopped. Tones and takes play only while
// the transport runs. Recording writes armed tracks' input into their
// RecordStream rings.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/core/AudioRingBuffer.h"
#include "rgsdaw/core/Realtime.h"
#include "rgsdaw/core/SpscQueue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace rgsdaw::audio {

struct MeterReading {
    float peakLeft = 0.0f;  // linear, highest sample since the last reading
    float peakRight = 0.0f;
};

// A live note from a MIDI keyboard, for one channel.
struct LiveEvent {
    std::uint32_t track = 0;
    std::uint8_t key = 60;
    float velocity = 0.0f;
    bool on = false;
};

// A key played on a MIDI keyboard while recording.
struct RecordedNote {
    std::uint32_t track = 0;
    std::uint8_t key = 60;
    float velocity = 0.0f;
    bool on = false;
    std::uint64_t frame = 0; // song position
};

class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // --- UI thread ---------------------------------------------------------
    // Queues a new graph. If the queue is full, keeps it and retries on the
    // next call or CollectGarbage, so the latest graph always gets through.
    void SetGraph(std::unique_ptr<RenderGraph> graph);
    // Frees graphs the audio thread has finished with; retries a pending graph.
    void CollectGarbage();
    // Play from the start. Record also writes armed tracks' input.
    void Play() noexcept;
    void Record() noexcept;
    // Play or record from `frame` (sequenced songs: the song position).
    void Play(std::uint64_t frame) noexcept;
    void Record(std::uint64_t frame) noexcept;
    void Stop() noexcept;
    bool IsPlaying() const noexcept { return playing_.load(std::memory_order_acquire); }
    bool IsRecording() const noexcept { return recording_.load(std::memory_order_acquire); }
    // True while stopped and silent long enough that the graph isn't being run (tests).
    bool Idling() const noexcept { return idling_.load(std::memory_order_relaxed); }
    // Idle skipping on (default) or off: off runs the graph every block while
    // stopped (for a plugin that needs blocks all the time; RGSDAW_NO_IDLE=1).
    // A key pressed or let go on a MIDI keyboard, for a channel: plays it now
    // (its instrument, or the built-in voice). Any one thread at a time.
    // False if the queue is full (the note is dropped).
    bool PlayLiveNote(std::uint32_t trackId, std::uint8_t key, float velocity, bool on) noexcept {
        return liveIn_.TryPush(LiveEvent{trackId, key, velocity, on});
    }
    // Where a MIDI keyboard plays: the selected channel (0: nowhere). Set on
    // the UI thread; MidiNote reads it on the audio thread.
    void SetLiveTarget(std::uint32_t trackId) noexcept { liveTarget_.store(trackId, std::memory_order_relaxed); }
    // A key from the MIDI device, on the audio thread before Process (the
    // device's MIDI arrives with its audio): plays on the live target, and
    // while recording is kept with its song position for the app.
    void MidiNote(std::uint8_t key, float velocity, bool on, std::uint32_t offset) noexcept;
    // The sustain pedal (MIDI CC 64), on the audio thread like MidiNote: while
    // it's down, keys let go keep sounding (and recording) until it comes up.
    void MidiSustain(bool down, std::uint32_t offset) noexcept;
    // Notes played while recording, oldest first (UI thread).
    bool TakeRecordedNote(RecordedNote& out) noexcept { return recordedNotes_.TryPop(out); }
    void SetIdleAllowed(bool allowed) noexcept { idleAllowed_.store(allowed, std::memory_order_relaxed); }
    std::uint64_t PositionFrames() const noexcept { return position_.load(std::memory_order_relaxed); }
    // Auditions a note on the built-in voice, through Master, playing or not
    // (clicking a piano key or placing a note). A new one replaces the last.
    void PreviewNote(float hz, float level, double seconds) noexcept;
    // The same through a channel: if the channel has an instrument, the
    // instrument plays `key` (and the channel's fader and sends apply);
    // otherwise the built-in voice plays `hz` through Master.
    void PreviewNote(std::uint32_t trackId, int key, float velocity, float hz, float level, double seconds) noexcept;
    // Moves the playhead (playing or stopped); applied at the next block.
    void Seek(std::uint64_t frame) noexcept;
    // Output peaks since the previous call (resets them).
    MeterReading ReadMeter() noexcept;
    // Post-fader peaks of the track using meter slot `slot` since the previous
    // read of that slot (resets it). Silent for unused slots.
    MeterReading ReadTrackMeter(std::uint32_t slot) noexcept;
    // What went out (after Master's fader), for the loudness meter: up to
    // `max` frames since the last call, oldest first. Keeps about 1.3 s; if
    // nobody reads for longer, the newest audio is dropped until they do.
    std::size_t ReadOutput(float* left, float* right, std::size_t max) noexcept;
    // Peak of one device input since the previous read of that input (resets it).
    float ReadInputPeak(std::uint32_t channel) noexcept;
    std::uint32_t InputChannelsSeen() const noexcept { return inputsSeen_.load(std::memory_order_relaxed); }
    std::uint64_t BlocksProcessed() const noexcept { return blocks_.load(std::memory_order_relaxed); }

    // --- audio thread --------------------------------------------------------
    // inputs: inputCount device input channels (may be 0 / null).
    // Writes `frames` samples to each of the two output channels.
    void Process(const float* const* inputs, std::uint32_t inputCount, float* left, float* right,
                 std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING {
        Process(nullptr, 0, left, right, frames);
    }

    // Stateless rendering of a track's clips into a block (public so tests
    // can compare the in-memory and streamed paths directly). `takes` holds
    // the track's takes by ScheduledAudio::source; a region whose take is
    // missing (index past the end, or null) is silent. True if any region
    // touched the block.
    static bool RenderScheduledAudio(const TrackSchedule& s, const Clip* const* takes, std::size_t takeCount,
                                     double sampleRate, std::uint64_t position, std::uint32_t frames, float* outL,
                                     float* outR) noexcept RGSDAW_NONBLOCKING;
    // The same for takes streamed from disk; tmpL/tmpR hold one block.
    static bool RenderScheduledStream(const TrackSchedule& s, const TakeStream* const* takes, std::size_t takeCount,
                                      double sampleRate, std::uint64_t position, std::uint32_t frames, float* outL,
                                      float* outR, float* tmpL, float* tmpR) noexcept RGSDAW_NONBLOCKING;
    // A track with one take (regions with source 0).
    static bool RenderScheduledAudio(const TrackSchedule& s, const Clip& take, double sampleRate, std::uint64_t position,
                                     std::uint32_t frames, float* outL, float* outR) noexcept RGSDAW_NONBLOCKING {
        const Clip* one = &take;
        return RenderScheduledAudio(s, &one, 1, sampleRate, position, frames, outL, outR);
    }
    static bool RenderScheduledStream(const TrackSchedule& s, const TakeStream& take, double sampleRate,
                                      std::uint64_t position, std::uint32_t frames, float* outL, float* outR, float* tmpL,
                                      float* tmpR) noexcept RGSDAW_NONBLOCKING {
        const TakeStream* one = &take;
        return RenderScheduledStream(s, &one, 1, sampleRate, position, frames, outL, outR, tmpL, tmpR);
    }

private:
    void SwapInNewGraph() noexcept RGSDAW_NONBLOCKING;
    void RenderChunk(const float* const* inputs, std::uint32_t inputCount, std::uint32_t offset, float* left,
                     float* right, std::uint32_t frames, std::uint64_t position, bool playing,
                     bool recording) noexcept RGSDAW_NONBLOCKING;
    static bool RenderScheduledNotes(const TrackSchedule& s, double sampleRate, std::uint64_t position,
                                     std::uint32_t frames, float* out) noexcept RGSDAW_NONBLOCKING;
    // Fills graph.events with this chunk's note events for an instrument
    // channel and returns how many. Keeps track.held up to date.
    std::uint32_t BuildInstrumentEvents(RenderGraph& graph, TrackNode& track, std::uint64_t position, std::uint32_t frames,
                                        bool playing) noexcept RGSDAW_NONBLOCKING;

    static void AddSend(RenderGraph& graph, SendNode& send, const float* srcL, const float* srcR, PanGains pan,
                        std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    static void StoreMax(std::atomic<float>& target, float value) noexcept RGSDAW_NONBLOCKING;

    static constexpr std::size_t kQueueSize = 64;
    core::SpscQueue<RenderGraph*, kQueueSize> incoming_;  // UI -> audio
    core::SpscQueue<RenderGraph*, kQueueSize> retired_;   // audio -> UI
    std::unique_ptr<RenderGraph> pending_;                // UI side: waiting for queue space

    RenderGraph* current_ = nullptr; // owned by the audio thread while active
    float appliedMasterGain_ = -1.0f; // audio thread: master gain applied last block
    core::AudioRingBuffer outLeft_{1u << 16};  // audio -> UI: the output, for the loudness meter
    core::AudioRingBuffer outRight_{1u << 16};
    std::atomic<bool> playing_{false};
    std::atomic<bool> recording_{false};
    std::atomic<bool> rewind_{false};
    static constexpr std::uint64_t kNoSeek = ~std::uint64_t{0};
    std::atomic<std::uint64_t> seek_{kNoSeek};
    // Preview note: UI writes the values, then bumps the serial (release).
    std::atomic<float> previewHz_{440.0f};
    std::atomic<float> previewLevel_{0.0f};
    std::atomic<double> previewSeconds_{0.0};
    std::atomic<std::uint32_t> previewSerial_{0};
    std::uint32_t previewSeen_ = 0;          // audio thread
    ScheduledNote previewNote_{};            // audio thread: start 0, end = length
    std::uint64_t previewPos_ = ~std::uint64_t{0}; // audio thread: frames into the note, or none
    // Live notes (a MIDI keyboard): any thread pushes (the app serialises its
    // producers), the audio thread drains them at the start of each block.
    core::SpscQueue<LiveEvent, 512> liveIn_;
    std::atomic<std::uint32_t> liveTarget_{0};
    core::SpscQueue<RecordedNote, 4096> recordedNotes_; // audio -> UI
    std::array<LiveEvent, 128> livePending_{}; // this block's, for instruments
    std::size_t livePendingCount_ = 0;
    // Built-in voice channels play live notes on their own voices, on a clock
    // that runs while stopped too.
    struct LiveVoice {
        std::uint32_t track = 0; // 0: free
        ScheduledNote note;
        bool held = false;
    };
    std::array<LiveVoice, 32> liveVoices_{};
    std::uint64_t liveClock_ = 0;
    std::uint32_t liveHeld_ = 0; // instrument keys held down (for idle)
    // Sustain pedal (audio thread): down, and the keys let go under it.
    bool pedalDown_ = false;
    std::array<bool, 128> sustained_{};
    void EmitMidiNote(std::uint8_t key, float velocity, bool on, std::uint32_t offset) noexcept;
    void TakeLiveNotes() noexcept;
    bool RenderLiveVoices(std::uint32_t trackId, double sampleRate, std::uint64_t clock, std::uint32_t frames, float* out) noexcept;
    // Idle (audio thread): how long the output has been silent while nothing
    // was going on. Past kIdleAfterSeconds the graph isn't run at all until
    // something starts (play, a preview, a new graph, an armed or monitored
    // channel): silence costs next to nothing.
    static constexpr double kIdleAfterSeconds = 1.0;
    static constexpr float kSilence = 1e-7f; // -140 dBFS
    std::uint64_t silentFrames_ = 0;
    std::atomic<bool> idling_{false};
    std::atomic<bool> idleAllowed_{true};
    bool Busy(bool playing) const noexcept;
    void ApplyAutomation(RenderGraph& g, std::uint64_t position) noexcept;
    // Metronome (audio thread): clicks due in this device block, and the one sounding.
    struct ClickEvent {
        std::uint32_t offset = 0;
        bool accent = false;
    };
    std::array<ClickEvent, 64> clicks_{};
    std::size_t clickCount_ = 0;
    std::size_t clickPos_ = ~std::size_t{0}; // samples into the sounding click, or none
    bool clickIsAccent_ = false;
    void ScheduleClicks(const RenderGraph& g, std::uint64_t position, std::uint32_t offset, std::uint32_t frames) noexcept;
    void MixClicks(const RenderGraph& g, float* left, float* right, std::uint32_t frames) noexcept;
    std::atomic<std::uint32_t> previewTrack_{0};    // 0: built-in voice
    std::atomic<int> previewKey_{60};
    std::atomic<float> previewVelocity_{0.8f};
    // Audio thread: the instrument preview note.
    struct InstrumentPreview {
        std::uint32_t track = 0;         // 0: none
        std::uint8_t key = 60;
        float velocity = 0.8f;
        bool onPending = false;
        std::uint64_t framesLeft = 0;    // until its note-off
        std::uint32_t releaseTrack = 0;  // a replaced preview still to release
        std::uint8_t releaseKey = 0;
    } instPreview_;
    std::atomic<std::uint64_t> position_{0};
    std::atomic<float> peakLeft_{0.0f};
    std::atomic<float> peakRight_{0.0f};
    std::array<std::atomic<float>, kMaxInputChannels> inputPeaks_{};
    std::array<std::atomic<float>, kMaxTrackMeters * 2> trackPeaks_{}; // L, R per slot
    std::atomic<std::uint32_t> inputsSeen_{0};
    std::atomic<std::uint64_t> blocks_{0};
};

} // namespace rgsdaw::audio
