#pragma once
// MIDI from keyboards and controllers, shared by the device backends: one
// place that turns MIDI bytes into what the engine plays, and lock-free
// queues for systems that deliver MIDI on their own threads (WinMM,
// CoreMIDI), drained on the audio thread before each block.

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/core/SpscQueue.h"

#include <array>
#include <cstdint>

namespace rgsdaw::audio {

// One short MIDI message (status and up to two data bytes).
struct MidiMessage {
    std::uint8_t status = 0;
    std::uint8_t data1 = 0;
    std::uint8_t data2 = 0;
};

// Plays one message on the engine (audio thread, before Process): note on
// and off, and the sustain pedal (CC 64). Others are ignored.
inline void PlayMidiMessage(Engine& engine, const MidiMessage& m, std::uint32_t offset) noexcept {
    const std::uint8_t kind = m.status & 0xF0;
    const std::uint8_t key = m.data1 & 0x7F;
    const std::uint8_t vel = m.data2 & 0x7F;
    if (kind == 0x90 && vel > 0) {
        engine.MidiNote(key, static_cast<float>(vel) / 127.0f, true, offset);
    } else if (kind == 0x80 || (kind == 0x90 && vel == 0)) {
        engine.MidiNote(key, 0.0f, false, offset);
    } else if (kind == 0xB0 && key == 64) {
        engine.MidiSustain(vel >= 64, offset);
    }
}

// Messages from up to kMaxPorts inputs, each with its own single-producer
// queue (each port's system thread is its one producer); the audio thread
// is the one consumer of all.
class MidiInputQueues {
public:
    static constexpr std::size_t kMaxPorts = 16;
    // The port's system thread.
    void Push(std::size_t port, const MidiMessage& m) noexcept {
        if (port < kMaxPorts) queues_[port].TryPush(m);
    }
    // The audio thread: everything waiting, in each port's order.
    void Drain(Engine& engine) noexcept {
        for (auto& q : queues_) {
            MidiMessage m;
            while (q.TryPop(m)) PlayMidiMessage(engine, m, 0);
        }
    }

private:
    std::array<core::SpscQueue<MidiMessage, 1024>, kMaxPorts> queues_{};
};

} // namespace rgsdaw::audio
