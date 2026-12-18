#include "rgsdaw/audio/Engine.h"

#include "rgsdaw/audio/TakeStream.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rgsdaw::audio {

namespace {

// A track's take table (by ScheduledAudio::source) holds something to play.
template <typename T>
bool HasAny(const std::vector<const T*>& table) noexcept {
    for (const T* t : table) {
        if (t != nullptr) return true;
    }
    return false;
}

// Every take it can play is mono (the pan law for a mono source applies).
template <typename T>
bool AllMono(const std::vector<const T*>& table) noexcept {
    for (const T* t : table) {
        if (t != nullptr && !t->IsMono()) return false;
    }
    return true;
}
constexpr double kTwoPi = 6.283185307179586;
constexpr float kQuarterPi = 0.7853981633974483f;
} // namespace

PanGains MonoPanGains(float pan) noexcept {
    const float p = std::clamp(pan, -1.0f, 1.0f);
    const float angle = (p + 1.0f) * kQuarterPi; // 0 .. pi/2
    return {std::cos(angle), std::sin(angle)};
}

PanGains StereoBalanceGains(float pan) noexcept {
    const float p = std::clamp(pan, -1.0f, 1.0f);
    return {p > 0.0f ? 1.0f - p : 1.0f, p < 0.0f ? 1.0f + p : 1.0f};
}

Engine::Engine() = default;

Engine::~Engine() {
    // By now the device is closed, so no audio thread is running.
    RenderGraph* graph = nullptr;
    while (incoming_.TryPop(graph)) {
        delete graph;
    }
    while (retired_.TryPop(graph)) {
        delete graph;
    }
    delete current_;
}

void Engine::SetGraph(std::unique_ptr<RenderGraph> graph) {
    pending_ = std::move(graph); // a newer graph replaces one still waiting
    CollectGarbage();
}

void Engine::CollectGarbage() {
    RenderGraph* old = nullptr;
    while (retired_.TryPop(old)) {
        delete old; // inserts, takes and record streams are released here, on the UI thread
    }
    if (pending_) {
        RenderGraph* raw = pending_.get();
        if (incoming_.TryPush(std::move(raw))) {
            pending_.release();
        }
    }
}

void Engine::Play() noexcept {
    recording_.store(false, std::memory_order_release);
    rewind_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Record() noexcept {
    rewind_.store(true, std::memory_order_release);
    recording_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Play(std::uint64_t frame) noexcept {
    // The seek is stored first, so the first block already starts at `frame`.
    rewind_.store(false, std::memory_order_release);
    Seek(frame);
    recording_.store(false, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Record(std::uint64_t frame) noexcept {
    rewind_.store(false, std::memory_order_release);
    Seek(frame);
    recording_.store(true, std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void Engine::Stop() noexcept {
    playing_.store(false, std::memory_order_release);
    recording_.store(false, std::memory_order_release);
}

MeterReading Engine::ReadMeter() noexcept {
    return {peakLeft_.exchange(0.0f, std::memory_order_acq_rel),
            peakRight_.exchange(0.0f, std::memory_order_acq_rel)};
}

MeterReading Engine::ReadTrackMeter(std::uint32_t slot) noexcept {
    if (slot >= kMaxTrackMeters) return {};
    return {trackPeaks_[slot * 2].exchange(0.0f, std::memory_order_relaxed),
            trackPeaks_[slot * 2 + 1].exchange(0.0f, std::memory_order_relaxed)};
}

float Engine::ReadInputPeak(std::uint32_t channel) noexcept {
    return channel < kMaxInputChannels ? inputPeaks_[channel].exchange(0.0f, std::memory_order_acq_rel) : 0.0f;
}

void Engine::StoreMax(std::atomic<float>& target, float value) noexcept {
    float seen = target.load(std::memory_order_relaxed);
    while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

void Engine::SwapInNewGraph() noexcept {
    // Only take a new graph if there is room to hand the old one back;
    // otherwise keep playing the current one until the UI catches up.
    while (incoming_.SizeApprox() > 0 && retired_.SizeApprox() < kQueueSize) {
        RenderGraph* next = nullptr;
        if (!incoming_.TryPop(next)) {
            break;
        }
        if (current_ != nullptr) {
            // Carry oscillator phase and applied gain/pan over by track id, so
            // a graph swap never clicks.
            for (TrackNode& track : next->tracks) {
                for (TrackNode& old : current_->tracks) {
                    if (old.id == track.id) {
                        track.phase = old.phase;
                        track.appliedGain = old.appliedGain;
                        track.appliedPan = old.appliedPan;
                        track.held = old.held;
                        track.instrumentNext = old.instrumentNext;
                        track.tailLeft = old.tailLeft; // a tail still ringing keeps ringing
                        track.lastMono = old.lastMono;
                        track.outputDelay.TakeOver(old.outputDelay); // compensation keeps its audio
                        for (ExtraOutputNode& x : track.extraOutputs) {
                            for (ExtraOutputNode& was : old.extraOutputs) {
                                if (was.output == x.output && was.busIndex == x.busIndex) x.delay.TakeOver(was.delay);
                            }
                        }
                        track.scheduleChanged = track.schedule != old.schedule;
                        // Sends keep their ramp when they still go to the same bus.
                        for (SendNode& send : track.sends) {
                            if (send.busIndex < 0 || static_cast<std::size_t>(send.busIndex) >= next->buses.size()) continue;
                            const std::uint32_t busId = next->buses[static_cast<std::size_t>(send.busIndex)].id;
                            for (SendNode& was : old.sends) {
                                if (was.busIndex >= 0 && static_cast<std::size_t>(was.busIndex) < current_->buses.size() &&
                                    current_->buses[static_cast<std::size_t>(was.busIndex)].id == busId) {
                                    send.appliedGain = was.appliedGain;
                                    send.delay.TakeOver(was.delay);
                                }
                            }
                        }
                        break;
                    }
                }
            }
            for (BusNode& bus : next->buses) {
                for (BusNode& old : current_->buses) {
                    if (old.id == bus.id) {
                        bus.appliedPan = old.appliedPan;
                        bus.outputDelay.TakeOver(old.outputDelay);
                    }
                }
            }
            RenderGraph* finished = current_;
            retired_.TryPush(std::move(finished)); // room checked above
        }
        current_ = next;
        silentFrames_ = 0; // a new graph runs at least until it's been silent a while
    }
}

namespace {

constexpr float kCentrePan = 0.70710678f; // the preview voice is centred: -3 dB each side

// The built-in voice: a sine with a soft attack, a decay to a sustain level,
// and a short release. Stateless: a sample depends only on how long ago the
// note started, so graph swaps never glitch it.
float VoiceSample(const ScheduledNote& n, std::uint64_t at, double sampleRate) noexcept RGSDAW_NONBLOCKING {
    const double t = static_cast<double>(at - n.start) / sampleRate;
    const double held = static_cast<double>(n.end - n.start) / sampleRate;
    double env = std::min(1.0, t / 0.003);                     // 3 ms attack
    env *= 0.45 + 0.55 * std::exp(-t / 0.18);                  // decay to 45%
    if (t > held) env *= std::max(0.0, 1.0 - (t - held) / kVoiceReleaseSeconds);
    const double phase = kTwoPi * static_cast<double>(n.hz) * t;
    const double wave = std::sin(phase) + 0.18 * std::sin(2.0 * phase); // a little body
    return static_cast<float>(env * wave) * n.level;
}

} // namespace

bool Engine::RenderScheduledNotes(const TrackSchedule& s, double sampleRate, std::uint64_t position, std::uint32_t frames,
                                  float* out) noexcept {
    std::memset(out, 0, frames * sizeof(float));
    const std::uint64_t blockEnd = position + frames;
    // Notes are sorted by start; anything sounding started within longestNote of the block.
    const std::uint64_t earliest = position > s.longestNote ? position - s.longestNote : 0;
    auto it = std::lower_bound(s.notes.begin(), s.notes.end(), earliest,
                               [](const ScheduledNote& n, std::uint64_t f) { return n.start < f; });
    const auto release = static_cast<std::uint64_t>(kVoiceReleaseSeconds * sampleRate);
    bool any = false;
    for (; it != s.notes.end() && it->start < blockEnd; ++it) {
        const std::uint64_t stop = it->end + release;
        if (stop <= position) continue;
        const std::uint64_t from = std::max(it->start, position);
        const std::uint64_t to = std::min(stop, blockEnd);
        for (std::uint64_t at = from; at < to; ++at) out[at - position] += VoiceSample(*it, at, sampleRate);
        any = true;
    }
    return any;
}

namespace {

// A multi-output instrument's extra outputs, after Render: routed ones go
// straight to their bus or Master through their compensation delay (muted
// with the channel), the rest are mixed into the main output (mainL/R).
void RouteExtraOutputs(RenderGraph& graph, TrackNode& track, float* masterL, float* masterR, float* mainL, float* mainR,
                       std::uint32_t frames) noexcept RGSDAW_NONBLOCKING {
    const std::uint32_t count = std::min(track.instrument->ExtraOutputCount(), kMaxExtraOutputs);
    const float gain = track.muted ? 0.0f : 1.0f;
    for (std::uint32_t o = 0; o < count; ++o) {
        const float* l = track.instrument->ExtraOutput(o, 0);
        const float* r = track.instrument->ExtraOutput(o, 1);
        const std::int32_t route = o < track.extraRoute.size() ? track.extraRoute[o] : -1;
        if (route < 0) {
            if (l == nullptr) continue;
            for (std::uint32_t i = 0; i < frames; ++i) {
                mainL[i] += l[i];
                mainR[i] += r != nullptr ? r[i] : l[i];
            }
            continue;
        }
        ExtraOutputNode& x = track.extraOutputs[static_cast<std::size_t>(route)];
        float* destL = masterL;
        float* destR = masterR;
        if (x.busIndex >= 0 && static_cast<std::size_t>(x.busIndex) < graph.buses.size()) {
            destL = graph.buses[static_cast<std::size_t>(x.busIndex)].left.data();
            destR = graph.buses[static_cast<std::size_t>(x.busIndex)].right.data();
        }
        const float g = x.silent ? 0.0f : gain;
        for (std::uint32_t i = 0; i < frames; ++i) {
            // Silence still goes through the delay, so it stays in step.
            float dl = l != nullptr ? l[i] * g : 0.0f;
            float dr = l != nullptr ? (r != nullptr ? r[i] : l[i]) * g : 0.0f;
            x.delay.Tick(dl, dr);
            destL[i] += dl;
            destR[i] += dr;
        }
    }
}

} // namespace

bool Engine::RenderScheduledAudio(const TrackSchedule& s, const Clip* const* takes, std::size_t takeCount,
                                  double sampleRate, std::uint64_t position, std::uint32_t frames, float* outL,
                                  float* outR) noexcept {
    std::memset(outL, 0, frames * sizeof(float));
    std::memset(outR, 0, frames * sizeof(float));
    const std::uint64_t blockEnd = position + frames;
    const double fade = std::max(1.0, 0.002 * sampleRate); // 2 ms at each edge: no clicks at cuts
    bool any = false;
    for (const ScheduledAudio& r : s.audio) {
        if (r.start >= blockEnd || r.end <= position) continue;
        if (r.source >= takeCount || takes[r.source] == nullptr) continue; // that take isn't loaded
        const Clip& take = *takes[r.source];
        const bool mono = take.IsMono();
        const std::size_t total = take.Frames();
        const std::uint64_t from = std::max(r.start, position);
        const std::uint64_t to = std::min(r.end, blockEnd);
        for (std::uint64_t at = from; at < to; ++at) {
            const std::uint64_t src = r.sourceOffset + (at - r.start);
            if (src >= total) break;
            const double edge = std::min(static_cast<double>(at - r.start), static_cast<double>(r.end - 1 - at));
            const float g = edge < fade ? static_cast<float>(edge / fade) : 1.0f;
            outL[at - position] += take.left[src] * g;
            outR[at - position] += (mono ? take.left[src] : take.right[src]) * g;
        }
        any = true;
    }
    return any;
}

bool Engine::RenderScheduledStream(const TrackSchedule& s, const TakeStream* const* takes, std::size_t takeCount,
                                   double sampleRate, std::uint64_t position, std::uint32_t frames, float* outL,
                                   float* outR, float* tmpL, float* tmpR) noexcept {
    std::memset(outL, 0, frames * sizeof(float));
    std::memset(outR, 0, frames * sizeof(float));
    const std::uint64_t blockEnd = position + frames;
    const double fade = std::max(1.0, 0.002 * sampleRate); // 2 ms at each edge, as for in-memory takes
    bool any = false;
    for (const ScheduledAudio& r : s.audio) {
        if (r.start >= blockEnd || r.end <= position) continue;
        const std::uint64_t from = std::max(r.start, position);
        const std::uint64_t to = std::min(r.end, blockEnd);
        if (r.source >= takeCount || takes[r.source] == nullptr) continue; // that take isn't open
        const auto n = static_cast<std::uint32_t>(to - from);
        takes[r.source]->Read(r.sourceOffset + (from - r.start), n, tmpL, tmpR); // unloaded parts are silence
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint64_t at = from + i;
            const double edge = std::min(static_cast<double>(at - r.start), static_cast<double>(r.end - 1 - at));
            const float g = edge < fade ? static_cast<float>(edge / fade) : 1.0f;
            outL[at - position] += tmpL[i] * g;
            outR[at - position] += tmpR[i] * g;
        }
        any = true;
    }
    return any;
}

void Engine::RenderChunk(const float* const* inputs, std::uint32_t inputCount, std::uint32_t offset, float* left,
                         float* right, std::uint32_t frames, std::uint64_t position, bool playing,
                         bool recording) noexcept {
    RenderGraph& graph = *current_;
    float* scratchL = graph.scratchLeft.data();
    float* scratchR = graph.scratchRight.data();
    auto inputChannel = [&](std::uint32_t channel) -> const float* {
        return channel < inputCount && inputs[channel] != nullptr ? inputs[channel] + offset : nullptr;
    };

    for (TrackNode& track : graph.tracks) {
        bool audible = false;
        bool mono = true;

        if (track.instrument) {
            // The instrument makes the channel's sound, every block, so its tails ring out.
            const std::uint32_t count = BuildInstrumentEvents(graph, track, position, frames, playing);
            track.instrument->Render(graph.events.data(), count, scratchL, scratchR, frames);
            RouteExtraOutputs(graph, track, left, right, scratchL, scratchR, frames);
            if (track.mainSilent) {
                std::memset(scratchL, 0, frames * sizeof(float));
                std::memset(scratchR, 0, frames * sizeof(float));
            }
            audible = true;
            mono = false;
        } else if (track.schedule && playing && track.source == SourceKind::TestTone) {
            audible = RenderScheduledNotes(*track.schedule, graph.sampleRate, position, frames, scratchL);
            if (audible) std::memcpy(scratchR, scratchL, frames * sizeof(float));
        } else if (track.source == SourceKind::TestTone) {
            if (playing) {
                const double step = kTwoPi * static_cast<double>(track.toneHz) / graph.sampleRate;
                double phase = track.phase;
                for (std::uint32_t i = 0; i < frames; ++i) {
                    scratchL[i] = track.toneLevel * static_cast<float>(std::sin(phase));
                    phase += step;
                    if (phase >= kTwoPi) phase -= kTwoPi;
                }
                track.phase = phase;
                std::memcpy(scratchR, scratchL, frames * sizeof(float));
                audible = true;
            }
        } else {
            // Live input: pick the track's channel(s). A channel the device
            // doesn't have reads as silence.
            const float* inL = inputChannel(track.inputLeft);
            const float* inR = track.stereo ? inputChannel(track.inputRight) : inL;
            mono = !track.stereo;

            if (recording && track.armed && track.record) {
                RecordStream& rec = *track.record;
                std::size_t written = 0;
                if (inL != nullptr) {
                    written = rec.left.Write(inL, frames);
                } else {
                    // Missing channel: record silence so the take stays in time.
                    std::memset(scratchL, 0, frames * sizeof(float));
                    written = rec.left.Write(scratchL, frames);
                }
                if (rec.channels > 1) {
                    if (inR != nullptr) {
                        rec.right.Write(inR, frames);
                    } else {
                        std::memset(scratchL, 0, frames * sizeof(float));
                        rec.right.Write(scratchL, frames);
                    }
                }
                if (written < frames) {
                    rec.droppedFrames.fetch_add(frames - written, std::memory_order_relaxed);
                }
            }

            if (track.monitor) {
                // Monitoring: the live input, whether or not we're playing.
                if (inL != nullptr) std::memcpy(scratchL, inL, frames * sizeof(float));
                else std::memset(scratchL, 0, frames * sizeof(float));
                if (inR != nullptr) std::memcpy(scratchR, inR, frames * sizeof(float));
                else std::memset(scratchR, 0, frames * sizeof(float));
                audible = true;
            } else if (playing && !track.armed && track.schedule && HasAny(track.streamTable)) {
                mono = AllMono(track.streamTable);
                audible = RenderScheduledStream(*track.schedule, track.streamTable.data(), track.streamTable.size(),
                                                graph.sampleRate, position, frames, scratchL, scratchR,
                                                graph.streamLeft.data(), graph.streamRight.data());
            } else if (playing && !track.armed && track.takeStream) {
                // The take from its start, in time with the transport, streamed.
                mono = track.takeStream->IsMono();
                track.takeStream->Read(position, frames, scratchL, scratchR);
                audible = true;
            } else if (playing && !track.armed && track.schedule && HasAny(track.takeTable)) {
                mono = AllMono(track.takeTable);
                audible = RenderScheduledAudio(*track.schedule, track.takeTable.data(), track.takeTable.size(), graph.sampleRate,
                                               position, frames, scratchL, scratchR);
            } else if (playing && !track.armed && track.take) {
                // Playback of the recorded take, in time with the transport.
                const Clip& clip = *track.take;
                mono = clip.IsMono();
                const std::size_t total = clip.Frames();
                for (std::uint32_t i = 0; i < frames; ++i) {
                    const std::uint64_t at = position + i;
                    const bool inside = at < total;
                    scratchL[i] = inside ? clip.left[at] : 0.0f;
                    scratchR[i] = inside ? (mono ? clip.left[at] : clip.right[at]) : 0.0f;
                }
                audible = true;
            }
        }

        // Live notes on a built-in voice channel, mixed with whatever it plays.
        if (!track.instrument && track.source == SourceKind::TestTone) {
            float* live = graph.streamLeft.data(); // free here: only take streams use it
            if (RenderLiveVoices(track.id, graph.sampleRate, liveClock_ + offset, frames, live)) {
                if (!audible) {
                    std::memset(scratchL, 0, frames * sizeof(float));
                    std::memset(scratchR, 0, frames * sizeof(float));
                }
                for (std::uint32_t i = 0; i < frames; ++i) {
                    scratchL[i] += live[i];
                    scratchR[i] += live[i];
                }
                audible = true;
                mono = true;
            }
        }

        if (audible) {
            // While it sounds, its chain's tail is kept topped up, plus what
            // is still on its way through latency and compensation delays.
            std::uint32_t tail = 0;
            for (const auto& insert : track.inserts) tail = std::max(tail, insert->TailFrames());
            const std::uint64_t total = std::uint64_t{tail} + track.latency + track.LongestDelay();
            track.tailLeft = static_cast<std::uint32_t>(std::min<std::uint64_t>(total, 0xFFFFFFFFu));
            track.lastMono = mono;
        } else if (track.tailLeft > 0 && (!track.inserts.empty() || track.HasDelay())) {
            // Silent source, but a reverb or delay is still ringing: run the
            // chain on silence until its tail is out.
            std::memset(scratchL, 0, frames * sizeof(float));
            std::memset(scratchR, 0, frames * sizeof(float));
            track.tailLeft = track.tailLeft > frames ? track.tailLeft - frames : 0;
            mono = track.lastMono; // same pan law as while it sounded, so the tail doesn't jump 3 dB
            audible = true;
        }
        if (!audible) {
            continue;
        }

        for (const auto& insert : track.inserts) insert->Process(scratchL, scratchR, frames);

        // Fader, mute and pan, ramped across the chunk so changes never click.
        // Mono sources use constant-power pan: centred, both speakers get the
        // same signal at -3 dB. Stereo sources use balance.
        const float target = track.muted ? 0.0f : track.gain;
        const PanGains pan = track.panBaked ? PanGains{1.0f, 1.0f} : (mono ? MonoPanGains(track.pan) : StereoBalanceGains(track.pan));
        const PanGains targetLR{target * pan.left, target * pan.right};
        const PanGains startLR = track.appliedPan.left < 0.0f ? targetLR : track.appliedPan;
        const float stepL = (targetLR.left - startLR.left) / static_cast<float>(frames);
        const float stepR = (targetLR.right - startLR.right) / static_cast<float>(frames);
        // Pre-fader sends: the signal with pan, before the fader and mute.
        for (SendNode& send : track.sends) {
            if (!send.preFader) continue;
            AddSend(graph, send, scratchL, scratchR, pan, frames);
        }
        float* destL = left;
        float* destR = right;
        if (track.outputIndex >= 0 && static_cast<std::size_t>(track.outputIndex) < graph.buses.size()) {
            destL = graph.buses[static_cast<std::size_t>(track.outputIndex)].left.data();
            destR = graph.buses[static_cast<std::size_t>(track.outputIndex)].right.data();
        }
        float gl = startLR.left;
        float gr = startLR.right;
        float trackPeakL = 0.0f;
        float trackPeakR = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            gl += stepL;
            gr += stepR;
            const float outL = scratchL[i] * gl;
            const float outR = scratchR[i] * gr;
            // Post-fader sends read the faded signal from scratch.
            scratchL[i] = outL;
            scratchR[i] = outR;
            trackPeakL = std::max(trackPeakL, std::fabs(outL));
            trackPeakR = std::max(trackPeakR, std::fabs(outR));
            float dl = outL;
            float dr = outR;
            track.outputDelay.Tick(dl, dr); // lines it up with slower paths
            destL[i] += dl;
            destR[i] += dr;
        }
        for (SendNode& send : track.sends) {
            if (send.preFader) continue;
            AddSend(graph, send, scratchL, scratchR, PanGains{1.0f, 1.0f}, frames);
        }
        if (track.meterSlot < kMaxTrackMeters) {
            StoreMax(trackPeaks_[track.meterSlot * 2], trackPeakL);
            StoreMax(trackPeaks_[track.meterSlot * 2 + 1], trackPeakR);
        }
        track.appliedGain = target;
        track.appliedPan = targetLR;
    }

    // Buses, feeders first: fader, pan and mute, meter, then into their target.
    for (std::size_t bi = 0; bi < graph.buses.size(); ++bi) {
        BusNode& bus = graph.buses[bi];
        const float target = bus.muted ? 0.0f : bus.gain;
        const PanGains pan = StereoBalanceGains(bus.pan);
        const PanGains targetLR{target * pan.left, target * pan.right};
        const PanGains startLR = bus.appliedPan.left < 0.0f ? targetLR : bus.appliedPan;
        const float stepL = (targetLR.left - startLR.left) / static_cast<float>(frames);
        const float stepR = (targetLR.right - startLR.right) / static_cast<float>(frames);
        float* destL = left;
        float* destR = right;
        if (bus.outputIndex > static_cast<std::int32_t>(bi) && static_cast<std::size_t>(bus.outputIndex) < graph.buses.size()) {
            destL = graph.buses[static_cast<std::size_t>(bus.outputIndex)].left.data();
            destR = graph.buses[static_cast<std::size_t>(bus.outputIndex)].right.data();
        }
        float gl = startLR.left, gr = startLR.right, peakL = 0.0f, peakR = 0.0f;
        float* inL = bus.left.data();
        float* inR = bus.right.data();
        for (const auto& insert : bus.inserts) insert->Process(inL, inR, frames);
        for (std::uint32_t i = 0; i < frames; ++i) {
            gl += stepL;
            gr += stepR;
            const float outL = inL[i] * gl;
            const float outR = inR[i] * gr;
            peakL = std::max(peakL, std::fabs(outL));
            peakR = std::max(peakR, std::fabs(outR));
            float dl = outL;
            float dr = outR;
            bus.outputDelay.Tick(dl, dr);
            destL[i] += dl;
            destR[i] += dr;
            inL[i] = 0.0f; // ready for the next chunk
            inR[i] = 0.0f;
        }
        if (bus.meterSlot < kMaxTrackMeters) {
            StoreMax(trackPeaks_[bus.meterSlot * 2], peakL);
            StoreMax(trackPeaks_[bus.meterSlot * 2 + 1], peakR);
        }
        bus.appliedPan = targetLR;
    }

    // Previews, into the mix (the scratch buffers are free once the channels are done).
    for (const auto& audition : graph.auditions) {
        audition->Render(nullptr, 0, scratchL, scratchR, frames);
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] += scratchL[i];
            right[i] += scratchR[i];
        }
    }

    // Master's insert chain, on the whole mix (a chunk is never longer than
    // maxBlockFrames, which effects are prepared for).
    for (const auto& insert : graph.masterInserts) insert->Process(left, right, frames);
}

void Engine::AddSend(RenderGraph& graph, SendNode& send, const float* srcL, const float* srcR, PanGains pan,
                     std::uint32_t frames) noexcept {
    if (send.busIndex < 0 || static_cast<std::size_t>(send.busIndex) >= graph.buses.size()) return;
    BusNode& bus = graph.buses[static_cast<std::size_t>(send.busIndex)];
    const float start = send.appliedGain < 0.0f ? send.gain : send.appliedGain;
    const float step = (send.gain - start) / static_cast<float>(frames);
    float g = start;
    for (std::uint32_t i = 0; i < frames; ++i) {
        g += step;
        float l = srcL[i] * pan.left * g;
        float r = srcR[i] * pan.right * g;
        send.delay.Tick(l, r);
        bus.left[i] += l;
        bus.right[i] += r;
    }
    send.appliedGain = send.gain;
}

void Engine::PreviewNote(float hz, float level, double seconds) noexcept {
    previewHz_.store(hz, std::memory_order_relaxed);
    previewLevel_.store(level, std::memory_order_relaxed);
    previewSeconds_.store(seconds, std::memory_order_relaxed);
    previewSerial_.fetch_add(1, std::memory_order_release);
}

void Engine::PreviewNote(std::uint32_t trackId, int key, float velocity, float hz, float level, double seconds) noexcept {
    previewTrack_.store(trackId, std::memory_order_relaxed);
    previewKey_.store(key, std::memory_order_relaxed);
    previewVelocity_.store(velocity, std::memory_order_relaxed);
    previewHz_.store(hz, std::memory_order_relaxed);
    previewLevel_.store(level, std::memory_order_relaxed);
    previewSeconds_.store(seconds, std::memory_order_relaxed);
    previewSerial_.fetch_add(1, std::memory_order_release);
}

std::uint32_t Engine::BuildInstrumentEvents(RenderGraph& graph, TrackNode& track, std::uint64_t position,
                                            std::uint32_t frames, bool playing) noexcept {
    NoteEvent* ev = graph.events.data();
    const std::uint32_t cap = static_cast<std::uint32_t>(graph.events.size());
    std::uint32_t count = 0;
    auto add = [&](std::uint32_t frame, NoteEventKind kind, std::uint8_t key, float velocity) {
        if (kind == NoteEventKind::Off) {
            if (track.held[key] == 0) return;
            --track.held[key];
        } else {
            if (count >= cap - 16) return; // keep room so note-offs are never lost
            if (track.held[key] == 255) return;
            ++track.held[key];
        }
        if (count < cap) ev[count++] = {frame, kind, key, velocity};
    };
    auto releaseAll = [&](std::uint32_t frame) {
        for (std::uint32_t k = 0; k < 128; ++k) {
            while (track.held[k] > 0) add(frame, NoteEventKind::Off, static_cast<std::uint8_t>(k), 0.0f);
        }
    };

    if (!playing) {
        if (track.instrumentNext != TrackNode::kNotPlaying) {
            releaseAll(0); // stopped: let go of everything (tails still ring)
            track.instrumentNext = TrackNode::kNotPlaying;
        }
    } else {
        if (track.instrumentNext != TrackNode::kNotPlaying && track.instrumentNext != position) {
            releaseAll(0); // loop wrap or seek: what was held belongs to another part of the song
        }
        track.instrumentNext = position + frames;
        if (track.scheduleChanged) {
            // The song was edited while playing: let go of held keys no note covers any more.
            track.scheduleChanged = false;
            for (std::uint32_t k = 0; k < 128; ++k) {
                if (track.held[k] == 0) continue;
                bool covered = false;
                if (track.schedule) {
                    const TrackSchedule& sc = *track.schedule;
                    const std::uint64_t from = position > sc.longestNote ? position - sc.longestNote : 0;
                    auto it0 = std::lower_bound(sc.notes.begin(), sc.notes.end(), from,
                                                [](const ScheduledNote& n, std::uint64_t f) { return n.start < f; });
                    for (auto it = it0; it != sc.notes.end(); ++it) {
                        const ScheduledNote& n = *it;
                        if (n.start >= position + frames) break;
                        if (n.key == k && n.start < position && n.end > position) {
                            covered = true;
                            break;
                        }
                    }
                }
                if (!covered) {
                    while (track.held[k] > 0) add(0, NoteEventKind::Off, static_cast<std::uint8_t>(k), 0.0f);
                }
            }
        }
        if (track.schedule) {
            const TrackSchedule& s = *track.schedule;
            const std::uint64_t blockEnd = position + frames;
            const std::uint64_t earliest = position > s.longestNote ? position - s.longestNote : 0;
            auto first = std::lower_bound(s.notes.begin(), s.notes.end(), earliest,
                                          [](const ScheduledNote& n, std::uint64_t f) { return n.start < f; });
            // Offs first (by frame order they are merged below), then ons.
            for (auto it = first; it != s.notes.end() && it->start < blockEnd; ++it) {
                if (it->end >= position && it->end < blockEnd && it->end > it->start) {
                    add(static_cast<std::uint32_t>(it->end - position), NoteEventKind::Off, it->key, 0.0f);
                }
            }
            for (auto it = first; it != s.notes.end() && it->start < blockEnd; ++it) {
                if (it->start >= position) {
                    add(static_cast<std::uint32_t>(it->start - position), NoteEventKind::On, it->key, it->velocity);
                }
            }
        }
    }

    // The preview note.
    if (instPreview_.releaseTrack == track.id) {
        add(0, NoteEventKind::Off, instPreview_.releaseKey, 0.0f);
        instPreview_.releaseTrack = 0;
    }
    if (instPreview_.track == track.id) {
        if (instPreview_.onPending) {
            add(0, NoteEventKind::On, instPreview_.key, instPreview_.velocity);
            instPreview_.onPending = false;
        }
        if (instPreview_.framesLeft < frames) {
            add(static_cast<std::uint32_t>(instPreview_.framesLeft), NoteEventKind::Off, instPreview_.key, 0.0f);
            instPreview_.track = 0;
            instPreview_.framesLeft = 0;
        } else {
            instPreview_.framesLeft -= frames;
        }
    }

    // Live notes from a keyboard, at the start of the block.
    for (std::size_t i = 0; i < livePendingCount_; ++i) {
        LiveEvent& e = livePending_[i];
        if (e.track != track.id) continue;
        add(0, e.on ? NoteEventKind::On : NoteEventKind::Off, e.key, e.velocity);
        if (e.on) ++liveHeld_;
        else if (liveHeld_ > 0) --liveHeld_;
        e.track = 0; // delivered
    }

    // Order by frame, offs before ons at the same frame (insertion sort: small, no allocation).
    for (std::uint32_t i = 1; i < count; ++i) {
        const NoteEvent e = ev[i];
        std::uint32_t j = i;
        auto before = [](const NoteEvent& a, const NoteEvent& b) {
            return a.frame < b.frame || (a.frame == b.frame && a.kind == NoteEventKind::Off && b.kind == NoteEventKind::On);
        };
        while (j > 0 && before(e, ev[j - 1])) {
            ev[j] = ev[j - 1];
            --j;
        }
        ev[j] = e;
    }
    return count;
}

void Engine::Seek(std::uint64_t frame) noexcept {
    seek_.store(frame == kNoSeek ? frame - 1 : frame, std::memory_order_release);
}

void Engine::Process(const float* const* inputs, std::uint32_t inputCount, float* left, float* right,
                     std::uint32_t frames) noexcept {
    SwapInNewGraph();
    std::memset(left, 0, frames * sizeof(float));
    std::memset(right, 0, frames * sizeof(float));
    blocks_.fetch_add(1, std::memory_order_relaxed);
    TakeLiveNotes();

    // Input meters run all the time, so levels can be set before recording.
    const std::uint32_t metered = std::min(inputCount, kMaxInputChannels);
    inputsSeen_.store(metered, std::memory_order_relaxed);
    for (std::uint32_t c = 0; c < metered; ++c) {
        if (inputs[c] == nullptr) continue;
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(inputs[c][i]));
        }
        StoreMax(inputPeaks_[c], peak);
    }

    bool playing = playing_.load(std::memory_order_acquire);
    const bool recording = playing && recording_.load(std::memory_order_acquire);
    const bool sequenced = current_ != nullptr && current_->sequenced;
    if (playing && rewind_.exchange(false, std::memory_order_acq_rel)) {
        position_.store(sequenced ? current_->startFrame : 0, std::memory_order_relaxed);
    }
    if (const std::uint64_t seek = seek_.exchange(kNoSeek, std::memory_order_acq_rel); seek != kNoSeek) {
        position_.store(seek, std::memory_order_relaxed);
    }
    std::uint64_t position = position_.load(std::memory_order_relaxed);

    // A preview note for a channel with an instrument goes to that instrument.
    bool instrumentPreviewTaken = false;
    if (const std::uint32_t serial = previewSerial_.load(std::memory_order_acquire);
        serial != previewSeen_ && current_ != nullptr) {
        const std::uint32_t trackId = previewTrack_.load(std::memory_order_relaxed);
        for (const TrackNode& t : current_->tracks) {
            if (trackId == 0 || t.id != trackId || !t.instrument) continue;
            previewSeen_ = serial;
            instrumentPreviewTaken = true;
            if (instPreview_.track != 0 && instPreview_.framesLeft > 0 && !instPreview_.onPending) {
                instPreview_.releaseTrack = instPreview_.track; // the last preview is still held
                instPreview_.releaseKey = instPreview_.key;
            }
            instPreview_.track = trackId;
            instPreview_.key = static_cast<std::uint8_t>(std::clamp(previewKey_.load(std::memory_order_relaxed), 0, 127));
            instPreview_.velocity = previewVelocity_.load(std::memory_order_relaxed);
            instPreview_.onPending = true;
            instPreview_.framesLeft = static_cast<std::uint64_t>(
                std::max(0.01, previewSeconds_.load(std::memory_order_relaxed)) * current_->sampleRate);
            break;
        }
    }

    // Idle: stopped and silent for a while, nothing pending: the output is
    // already zeroed, so skip the graph. The loudness meter still gets the
    // silence, so it falls as it should.
    if (current_ != nullptr && idleAllowed_.load(std::memory_order_relaxed) && !Busy(playing) &&
        silentFrames_ >= static_cast<std::uint64_t>(kIdleAfterSeconds * current_->sampleRate)) {
        idling_.store(true, std::memory_order_relaxed);
        const std::size_t room = std::min(outLeft_.AvailableToWrite(), outRight_.AvailableToWrite());
        const std::size_t n = std::min<std::size_t>(room, frames);
        outLeft_.Write(left, n);
        outRight_.Write(right, n);
        return;
    }
    idling_.store(false, std::memory_order_relaxed);

    if (current_ != nullptr) {
        // Device blocks longer than the graph's scratch size are split, and so
        // are blocks that cross the loop end or the song end.
        const RenderGraph& g = *current_;
        const bool loop = sequenced && g.loop && g.loopEnd > g.loopStart;
        std::uint32_t done = 0;
        while (done < frames) {
            std::uint32_t chunk = std::min(frames - done, g.maxBlockFrames);
            if (playing && loop && position < g.loopEnd) {
                chunk = static_cast<std::uint32_t>(std::min<std::uint64_t>(chunk, g.loopEnd - position));
            } else if (playing && sequenced && !loop && position < g.endFrame) {
                chunk = static_cast<std::uint32_t>(std::min<std::uint64_t>(chunk, g.endFrame - position));
            }
            // Automation moves at least every 128 frames (~3 ms), so effect
            // parameters and steep curves follow the clip closely.
            if (playing && !g.automation.empty()) chunk = std::min<std::uint32_t>(chunk, 128);
            ApplyAutomation(*current_, position);
            RenderChunk(inputs, inputCount, done, left + done, right + done, chunk, position, playing, recording);
            if (playing && sequenced && g.metronome) ScheduleClicks(g, position, done, chunk);
            done += chunk;
            if (!playing) continue;
            position += chunk;
            if (loop && position >= g.loopEnd) {
                position = g.loopStart;
            } else if (sequenced && !loop && position >= g.endFrame && !recording) {
                // The song is over: stop and go back to the start marker.
                playing = false;
                playing_.store(false, std::memory_order_release);
                position = g.startFrame;
            }
        }
        position_.store(position, std::memory_order_relaxed);
    } else if (playing) {
        position_.store(position + frames, std::memory_order_relaxed);
    }

    // The preview note, if one is sounding.
    if (const std::uint32_t serial = previewSerial_.load(std::memory_order_acquire); serial != previewSeen_ && !instrumentPreviewTaken) {
        previewSeen_ = serial;
        const double rate = current_ != nullptr ? current_->sampleRate : 48000.0;
        previewNote_.start = 0;
        previewNote_.end = static_cast<std::uint64_t>(std::max(0.01, previewSeconds_.load(std::memory_order_relaxed)) * rate);
        previewNote_.hz = previewHz_.load(std::memory_order_relaxed);
        previewNote_.level = previewLevel_.load(std::memory_order_relaxed);
        previewPos_ = 0;
    }
    if (previewPos_ != ~std::uint64_t{0} && current_ != nullptr) {
        const double rate = current_->sampleRate;
        const auto stop = previewNote_.end + static_cast<std::uint64_t>(kVoiceReleaseSeconds * rate);
        for (std::uint32_t i = 0; i < frames && previewPos_ < stop; ++i, ++previewPos_) {
            const float v = VoiceSample(previewNote_, previewPos_, rate) * kCentrePan;
            left[i] += v;
            right[i] += v;
        }
        if (previewPos_ >= stop) previewPos_ = ~std::uint64_t{0};
    }

    // Master volume, ramped across the block.
    if (current_ != nullptr && frames > 0) {
        const float target = current_->masterGain;
        const float start = appliedMasterGain_ < 0.0f ? target : appliedMasterGain_;
        if (start != 1.0f || target != 1.0f) {
            const float step = (target - start) / static_cast<float>(frames);
            float g = start;
            for (std::uint32_t i = 0; i < frames; ++i) {
                g += step;
                left[i] *= g;
                right[i] *= g;
            }
        }
        appliedMasterGain_ = target;
    }

    float peakL = 0.0f;
    float peakR = 0.0f;
    for (std::uint32_t i = 0; i < frames; ++i) {
        peakL = std::max(peakL, std::fabs(left[i]));
        peakR = std::max(peakR, std::fabs(right[i]));
    }
    StoreMax(peakLeft_, peakL);
    StoreMax(peakRight_, peakR);
    // Counting toward idle: silent output while nothing's going on.
    if (peakL <= kSilence && peakR <= kSilence && !Busy(playing_.load(std::memory_order_relaxed))) {
        silentFrames_ += frames;
    } else {
        silentFrames_ = 0;
    }
    // The loudness meter's copy: both channels or neither, so they stay in step.
    const std::size_t room = std::min(outLeft_.AvailableToWrite(), outRight_.AvailableToWrite());
    const std::size_t n = std::min<std::size_t>(room, frames);
    outLeft_.Write(left, n);
    outRight_.Write(right, n);

    // The metronome goes on last: heard, but not metered or in the master volume.
    if (current_ != nullptr) MixClicks(*current_, left, right, frames);
    clickCount_ = 0;

    // Live notes: this block's are delivered; finished voices free up.
    livePendingCount_ = 0;
    liveClock_ += frames;
    if (current_ != nullptr) {
        const auto release = static_cast<std::uint64_t>(kVoiceReleaseSeconds * current_->sampleRate);
        for (LiveVoice& v : liveVoices_) {
            if (v.track != 0 && !v.held && liveClock_ > v.note.end + release) v.track = 0;
        }
    }
}

void Engine::MidiNote(std::uint8_t key, float velocity, bool on, std::uint32_t offset) noexcept {
    key &= 0x7F;
    if (!on && pedalDown_) {
        // Sustain pedal down: the key's release waits for the pedal.
        sustained_[key] = true;
        return;
    }
    if (on && sustained_[key]) {
        // Struck again while ringing on the pedal: end that note first.
        sustained_[key] = false;
        EmitMidiNote(key, 0.0f, false, offset);
    }
    EmitMidiNote(key, velocity, on, offset);
}

void Engine::MidiSustain(bool down, std::uint32_t offset) noexcept {
    pedalDown_ = down;
    if (down) return;
    for (std::uint8_t key = 0; key < 128; ++key) {
        if (!sustained_[key]) continue;
        sustained_[key] = false;
        EmitMidiNote(key, 0.0f, false, offset);
    }
}

void Engine::EmitMidiNote(std::uint8_t key, float velocity, bool on, std::uint32_t offset) noexcept {
    const std::uint32_t target = liveTarget_.load(std::memory_order_relaxed);
    if (target == 0) return;
    PlayLiveNote(target, key, velocity, on);
    if (recording_.load(std::memory_order_acquire) && playing_.load(std::memory_order_acquire)) {
        recordedNotes_.TryPush(RecordedNote{target, key, velocity, on, position_.load(std::memory_order_relaxed) + offset});
    }
}

void Engine::TakeLiveNotes() noexcept {
    LiveEvent e;
    while (liveIn_.TryPop(e)) {
        if (current_ == nullptr) continue;
        const TrackNode* t = nullptr;
        for (const TrackNode& n : current_->tracks) {
            if (n.id == e.track) {
                t = &n;
                break;
            }
        }
        if (t == nullptr) continue;
        if (t->instrument) {
            if (livePendingCount_ < livePending_.size()) livePending_[livePendingCount_++] = e;
            continue;
        }
        if (t->source != SourceKind::TestTone) continue; // an audio input channel has nothing to play notes with
        if (e.on) {
            // A free voice, or else the oldest one.
            LiveVoice* v = nullptr;
            for (LiveVoice& c : liveVoices_) {
                if (c.track == 0) {
                    v = &c;
                    break;
                }
            }
            if (v == nullptr) {
                v = &liveVoices_[0];
                for (LiveVoice& c : liveVoices_) {
                    if (c.note.start < v->note.start) v = &c;
                }
            }
            v->track = e.track;
            v->held = true;
            v->note.start = liveClock_;
            v->note.end = ~std::uint64_t{0} >> 2; // until the key comes up
            v->note.hz = 440.0f * std::pow(2.0f, static_cast<float>(static_cast<int>(e.key) - 69) / 12.0f);
            v->note.level = 0.25f * std::clamp(e.velocity, 0.0f, 1.0f); // as the schedule's kVoiceLevel
            v->note.key = e.key;
        } else {
            for (LiveVoice& v : liveVoices_) {
                if (v.track == e.track && v.held && v.note.key == e.key) {
                    v.held = false;
                    v.note.end = std::max(liveClock_, v.note.start + 1);
                }
            }
        }
    }
}

bool Engine::RenderLiveVoices(std::uint32_t trackId, double sampleRate, std::uint64_t clock, std::uint32_t frames, float* out) noexcept {
    bool any = false;
    const auto release = static_cast<std::uint64_t>(kVoiceReleaseSeconds * sampleRate);
    for (const LiveVoice& v : liveVoices_) {
        if (v.track != trackId) continue;
        if (!any) std::memset(out, 0, frames * sizeof(float));
        any = true;
        const std::uint64_t stop = v.held ? ~std::uint64_t{0} : v.note.end + release;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const std::uint64_t at = clock + i;
            if (at < v.note.start || at >= stop) continue;
            out[i] += VoiceSample(v.note, at, sampleRate);
        }
    }
    return any;
}

void Engine::ApplyAutomation(RenderGraph& g, std::uint64_t position) noexcept {
    using Kind = RenderGraph::AutomationLane::Kind;
    for (RenderGraph::AutomationLane& lane : g.automation) {
        if (position < lane.activeFrom) continue;
        const float v = lane.ValueAt(position);
        switch (lane.kind) {
        case Kind::TrackGain:
            if (lane.index < g.tracks.size()) g.tracks[lane.index].gain = v;
            break;
        case Kind::TrackPan:
            if (lane.index < g.tracks.size()) g.tracks[lane.index].pan = v;
            break;
        case Kind::BusGain:
            if (lane.index < g.buses.size()) g.buses[lane.index].gain = v;
            break;
        case Kind::BusPan:
            if (lane.index < g.buses.size()) g.buses[lane.index].pan = v;
            break;
        case Kind::MasterGain: g.masterGain = v; break;
        case Kind::InsertParam:
            if (lane.insert && v != lane.lastSent) {
                lane.insert->SetAutomatedParam(lane.param, v);
                lane.lastSent = v;
            }
            break;
        case Kind::InstrumentParam:
            if (lane.instrument && v != lane.lastSent) {
                lane.instrument->SetAutomatedParam(lane.param, v);
                lane.lastSent = v;
            }
            break;
        }
    }
}

bool Engine::Busy(bool playing) const noexcept {
    if (playing) return true;
    if (previewSerial_.load(std::memory_order_acquire) != previewSeen_) return true; // a preview just asked for
    if (previewPos_ != ~std::uint64_t{0} || clickPos_ != ~std::size_t{0}) return true;
    if (instPreview_.track != 0 && (instPreview_.framesLeft > 0 || instPreview_.onPending)) return true;
    if (instPreview_.releaseTrack != 0) return true;
    if (livePendingCount_ > 0 || liveHeld_ > 0) return true; // live keys down on an instrument
    for (const LiveVoice& v : liveVoices_) {
        if (v.track != 0) return true;
    }
    if (current_ != nullptr) {
        for (const TrackNode& t : current_->tracks) {
            if (t.armed || t.monitor) return true; // live input
        }
    }
    return false;
}

void Engine::ScheduleClicks(const RenderGraph& g, std::uint64_t position, std::uint32_t offset, std::uint32_t frames) noexcept {
    if (g.framesPerBeat <= 0.0) return;
    // What's heard now left the transport the mix's latency ago.
    const std::uint64_t lag = g.latencyFrames;
    if (position + frames <= lag) return;
    const std::uint64_t from = position >= lag ? position - lag : 0;
    const std::uint64_t to = position + frames - lag;
    const std::uint32_t skip = static_cast<std::uint32_t>(position >= lag ? 0 : lag - position);
    auto beatFrame = [&](std::uint64_t n) { return static_cast<std::uint64_t>(std::llround(static_cast<double>(n) * g.framesPerBeat)); };
    auto n = static_cast<std::uint64_t>(std::ceil(static_cast<double>(from) / g.framesPerBeat));
    if (n > 0 && beatFrame(n - 1) >= from) --n; // rounding: don't miss a beat exactly at `from`
    for (; beatFrame(n) < to && clickCount_ < clicks_.size(); ++n) {
        const std::uint64_t at = beatFrame(n);
        if (at < from) continue;
        clicks_[clickCount_++] = {offset + skip + static_cast<std::uint32_t>(at - from), g.beatsPerBar > 0 && n % g.beatsPerBar == 0};
    }
}

void Engine::MixClicks(const RenderGraph& g, float* left, float* right, std::uint32_t frames) noexcept {
    std::size_t next = 0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        while (next < clickCount_ && clicks_[next].offset <= i) {
            if (clicks_[next].offset == i) {
                clickPos_ = 0;
                clickIsAccent_ = clicks_[next].accent;
            }
            ++next;
        }
        if (clickPos_ == ~std::size_t{0}) {
            if (next >= clickCount_) break; // nothing sounding and nothing due
            continue;
        }
        const std::vector<float>& c = clickIsAccent_ ? g.clickAccent : g.clickBeat;
        if (clickPos_ >= c.size()) {
            clickPos_ = ~std::size_t{0};
            continue;
        }
        const float v = c[clickPos_++] * g.metronomeLevel;
        left[i] += v;
        right[i] += v;
    }
}

std::size_t Engine::ReadOutput(float* left, float* right, std::size_t max) noexcept {
    const std::size_t n = std::min({max, outLeft_.AvailableToRead(), outRight_.AvailableToRead()});
    outLeft_.Read(left, n);
    outRight_.Read(right, n);
    return n;
}

} // namespace rgsdaw::audio
