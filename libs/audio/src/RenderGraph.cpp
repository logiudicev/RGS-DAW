#include "rgsdaw/audio/RenderGraph.h"

#include <algorithm>

namespace rgsdaw::audio {

namespace {

// A latency we trust: a plugin reporting more than this is wrong, and
// compensating it would only take memory and push everything late.
std::uint32_t Sane(std::uint32_t frames, double sampleRate) {
    return std::min(frames, static_cast<std::uint32_t>(sampleRate * 2.0));
}

} // namespace

void RenderGraph::CompensateLatency() {
    const std::uint32_t block = blockFrames > 0 ? std::min(blockFrames, maxBlockFrames) : maxBlockFrames;
    const auto busCount = static_cast<std::int32_t>(buses.size());
    auto toBus = [&](std::int32_t index) { return index >= 0 && index < busCount; };

    // How late each channel's chain is, and the latest input each bus and
    // Master gets.
    std::vector<std::uint32_t> busIn(buses.size(), 0);
    std::uint32_t masterIn = 0;
    for (TrackNode& t : tracks) {
        std::uint32_t lat = t.instrument ? Sane(t.instrument->LatencyAt(block), sampleRate) : 0;
        for (const auto& insert : t.inserts) lat += Sane(insert->LatencyAt(block), sampleRate);
        t.latency = lat;
        if (toBus(t.outputIndex)) {
            busIn[static_cast<std::size_t>(t.outputIndex)] = std::max(busIn[static_cast<std::size_t>(t.outputIndex)], lat);
        } else {
            masterIn = std::max(masterIn, lat);
        }
        for (const SendNode& s : t.sends) {
            if (toBus(s.busIndex)) busIn[static_cast<std::size_t>(s.busIndex)] = std::max(busIn[static_cast<std::size_t>(s.busIndex)], lat);
        }
    }
    for (std::size_t b = 0; b < buses.size(); ++b) {
        BusNode& bus = buses[b];
        std::uint32_t lat = busIn[b];
        for (const auto& insert : bus.inserts) lat += Sane(insert->LatencyAt(block), sampleRate);
        bus.latency = lat;
        if (bus.outputIndex > static_cast<std::int32_t>(b) && toBus(bus.outputIndex)) {
            busIn[static_cast<std::size_t>(bus.outputIndex)] = std::max(busIn[static_cast<std::size_t>(bus.outputIndex)], lat);
        } else {
            masterIn = std::max(masterIn, lat);
        }
    }

    // Each path waits for the latest one where they meet.
    for (TrackNode& t : tracks) {
        const std::uint32_t meet = toBus(t.outputIndex) ? busIn[static_cast<std::size_t>(t.outputIndex)] : masterIn;
        t.outputDelay.Resize(meet - t.latency);
        for (SendNode& s : t.sends) {
            s.delay.Resize(toBus(s.busIndex) ? busIn[static_cast<std::size_t>(s.busIndex)] - t.latency : 0);
        }
    }
    for (std::size_t b = 0; b < buses.size(); ++b) {
        BusNode& bus = buses[b];
        const bool feedsBus = bus.outputIndex > static_cast<std::int32_t>(b) && toBus(bus.outputIndex);
        const std::uint32_t meet = feedsBus ? busIn[static_cast<std::size_t>(bus.outputIndex)] : masterIn;
        bus.outputDelay.Resize(meet - bus.latency);
    }
    latencyFrames = masterIn;
    for (const auto& insert : masterInserts) latencyFrames += Sane(insert->LatencyAt(block), sampleRate);
}

} // namespace rgsdaw::audio
