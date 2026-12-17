#pragma once
// Audio exchange between the DAW and a plugin host process (Linux).
//
// One SharedAudio block lives in shared memory (memfd) mapped by both sides.
// Requests are numbered. For request n the DAW writes the dry input to
// in[n % 2], publishes requestSeq = n + 1 and wakes the host with a futex.
// The host processes in[n % 2] into out[n % 2] and publishes doneSeq = n + 1.
// On its next block the DAW reads out[n % 2]. So the plugin adds exactly one
// block of latency, and the DAW's audio thread never waits for the host: a
// late or dead host means that block is silent.
//
// Note events for instruments travel with the input in the same slot, at
// frames inside that block.
//
// Slot safety: the DAW only writes request n if doneSeq >= n - 1, so the host
// has finished request n - 2, which used the same slot.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/core/Realtime.h"

#include <atomic>
#include <cstdint>

namespace rgsdaw::plugins {

inline constexpr std::uint32_t kSharedAudioMagic = 0x52475344; // "RGSD"
inline constexpr std::uint32_t kSharedAudioVersion = 2;
inline constexpr std::uint32_t kMaxBlockFrames = 4096;
inline constexpr std::uint32_t kChannels = 2;

struct alignas(core::kCacheLineSize) AudioSlot {
    std::uint32_t frames = 0;
    std::uint32_t eventCount = 0; // in[] slots only
    audio::NoteEvent events[audio::kMaxBlockEvents];
    float samples[kChannels][kMaxBlockFrames];
};

struct SharedAudio {
    std::uint32_t magic = kSharedAudioMagic;
    std::uint32_t version = kSharedAudioVersion;
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> requestSeq{0}; // written by the DAW
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> doneSeq{0};    // written by the host
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> stop{0};       // DAW asks the host to exit
    AudioSlot in[2];
    AudioSlot out[2];
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "futexes need lock-free 32-bit atomics");

// Futex helpers on a 32-bit atomic in shared memory (non-private futexes, so
// they work across processes).
// Wake never blocks and is safe on the audio thread.
void FutexWake(std::atomic<std::uint32_t>& word) noexcept RGSDAW_NONBLOCKING;
// Sleeps while word == expected, up to timeoutMs. Not for the audio thread.
void FutexWait(std::atomic<std::uint32_t>& word, std::uint32_t expected, int timeoutMs) noexcept;

} // namespace rgsdaw::plugins
