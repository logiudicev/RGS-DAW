#pragma once
// Audio exchange between the DAW and a plugin host process.
//
// One SharedAudio block lives in shared memory (ipc::SharedMemory) mapped by
// both sides. Requests are numbered. For request n the DAW writes the dry
// input to in[n % 2], publishes requestSeq = n + 1 and wakes the host
// (ipc::Signal).
// The host processes in[n % 2] into out[n % 2] and publishes doneSeq = n + 1.
// On its next block the DAW reads out[n % 2]. So the plugin adds exactly one
// block of latency, and the DAW's audio thread never waits for the host: a
// late or dead host means that block is silent.
//
// Note events for instruments travel with the input in the same slot, at
// frames inside that block; so do parameter changes (automation), for any
// plugin.
//
// Slot safety: the DAW only writes request n if doneSeq >= n - 1, so the host
// has finished request n - 2, which used the same slot.
//
// Multi-output instruments (drum kits): an instrument's block has room for
// extraOutputs more stereo outputs, two ExtraOutSlots right after the
// SharedAudio (out[n % 2]'s extra outputs are in the ExtraOutSlot n % 2), so
// every output of a block crosses together, sample-aligned. The DAW sets
// extraOutputs (0 for effects: no extra room); the host fills the first
// min(extraOutputs, the plugin's) of them.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/core/Realtime.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rgsdaw::plugins {

inline constexpr std::uint32_t kSharedAudioMagic = 0x52475344; // "RGSD"
inline constexpr std::uint32_t kSharedAudioVersion = 4; // 4: parameter events
inline constexpr std::uint32_t kMaxBlockFrames = 4096;
inline constexpr std::uint32_t kChannels = 2;

struct alignas(core::kCacheLineSize) AudioSlot {
    std::uint32_t frames = 0;
    std::uint32_t eventCount = 0; // in[] slots only
    audio::NoteEvent events[audio::kMaxBlockEvents];
    std::uint32_t paramCount = 0; // in[] slots only: automation for this block
    audio::ParamEvent params[audio::kMaxBlockParamEvents];
    float samples[kChannels][kMaxBlockFrames];
};

struct SharedAudio {
    std::uint32_t magic = kSharedAudioMagic;
    std::uint32_t version = kSharedAudioVersion;
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> requestSeq{0}; // written by the DAW
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> doneSeq{0};    // written by the host
    alignas(core::kCacheLineSize) std::atomic<std::uint32_t> stop{0};       // DAW asks the host to exit
    std::uint32_t extraOutputs = 0; // room for this many outputs beyond the main one (set by the DAW)
    AudioSlot in[2];
    AudioSlot out[2];
};

struct alignas(core::kCacheLineSize) ExtraOutSlot {
    float samples[audio::kMaxExtraOutputs * kChannels][kMaxBlockFrames]; // output i: channels 2i, 2i + 1
};

// The size of the shared block, with or without room for extra outputs.
inline std::size_t SharedAudioBytes(std::uint32_t extraOutputs) noexcept {
    return sizeof(SharedAudio) + (extraOutputs > 0 ? 2 * sizeof(ExtraOutSlot) : 0);
}
// The extra outputs of slot `slot` (0 or 1), or null if there is no room for them.
inline ExtraOutSlot* ExtraOut(SharedAudio& s, std::uint32_t slot) noexcept {
    if (s.extraOutputs == 0) return nullptr;
    return reinterpret_cast<ExtraOutSlot*>(reinterpret_cast<unsigned char*>(&s) + sizeof(SharedAudio)) + slot;
}

static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "shared counters need lock-free 32-bit atomics");
static_assert(sizeof(SharedAudio) % alignof(ExtraOutSlot) == 0, "the extra outputs follow the block, aligned");

} // namespace rgsdaw::plugins
