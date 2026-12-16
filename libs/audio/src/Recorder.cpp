#include "rgsdaw/audio/Recorder.h"

#include <algorithm>
#include <chrono>

namespace rgsdaw::audio {

namespace {
constexpr std::size_t kDrainChunk = 4096;
constexpr auto kDrainInterval = std::chrono::milliseconds(10);
} // namespace

Recorder::~Recorder() {
    if (running_.load()) {
        Stop();
    }
}

bool Recorder::Start(const std::vector<TakeRequest>& takes, std::uint32_t sampleRate, std::string& error,
                     std::uint32_t latencyFrames) {
    if (running_.load()) {
        error = "already recording";
        return false;
    }
    active_.clear();
    const std::size_t ringFrames = static_cast<std::size_t>(sampleRate) * 4;
    for (const TakeRequest& take : takes) {
        Active a;
        a.request = take;
        a.stream = std::make_shared<RecordStream>(take.channels, ringFrames);
        a.writer = std::make_unique<WavWriter>();
        a.skipRemaining = latencyFrames;
        if (!a.writer->Open(take.file, sampleRate, take.channels, error)) {
            active_.clear();
            return false;
        }
        active_.push_back(std::move(a));
    }
    bufferL_.assign(kDrainChunk, 0.0f);
    bufferR_.assign(kDrainChunk, 0.0f);
    running_.store(true);
    disk_ = std::thread([this] {
        while (running_.load()) {
            DrainAll();
            std::this_thread::sleep_for(kDrainInterval);
        }
    });
    return true;
}

std::shared_ptr<RecordStream> Recorder::StreamFor(std::uint32_t trackId) const {
    for (const Active& a : active_) {
        if (a.request.trackId == trackId) return a.stream;
    }
    return nullptr;
}

void Recorder::DrainAll() {
    for (Active& a : active_) {
        RecordStream& s = *a.stream;
        while (true) {
            // Read left and right in step: the audio thread writes both in the
            // same block, so taking the smaller count keeps them aligned.
            std::size_t n = std::min(kDrainChunk, s.left.AvailableToRead());
            if (s.channels > 1) n = std::min(n, s.right.AvailableToRead());
            if (n == 0) break;
            s.left.Read(bufferL_.data(), n);
            if (s.channels > 1) s.right.Read(bufferR_.data(), n);
            // Latency compensation: drop the first frames of the take.
            const std::size_t skip = std::min<std::size_t>(a.skipRemaining, n);
            a.skipRemaining -= static_cast<std::uint32_t>(skip);
            if (skip < n) {
                a.writer->Append(bufferL_.data() + skip, s.channels > 1 ? bufferR_.data() + skip : nullptr, n - skip);
            }
        }
    }
}

std::vector<FinishedTake> Recorder::Stop() {
    std::vector<FinishedTake> finished;
    if (!running_.load()) {
        return finished;
    }
    // Let the audio thread finish its current block, then stop the disk thread.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    running_.store(false);
    if (disk_.joinable()) disk_.join();
    DrainAll(); // whatever arrived after the last pass
    for (Active& a : active_) {
        a.writer->Close();
        finished.push_back({a.request.trackId, a.request.file, a.writer->FramesWritten(),
                            a.stream->droppedFrames.load()});
    }
    active_.clear();
    return finished;
}

} // namespace rgsdaw::audio
