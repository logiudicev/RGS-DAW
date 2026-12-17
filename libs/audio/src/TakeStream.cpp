#include "rgsdaw/audio/TakeStream.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace rgsdaw::audio {

namespace {

// 64-bit seek (takes can pass 2 GB).
bool Seek(std::FILE* f, std::uint64_t offset) {
#if defined(_MSC_VER)
    return _fseeki64(f, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

// Reads frames [from, from + count) of the file, decoded to float.
bool ReadFrames(const std::filesystem::path& path, const WavLayout& layout, std::uint64_t from, std::size_t count,
                std::vector<std::uint8_t>& raw, float* left, float* right) {
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) return false;
    raw.resize(count * layout.BytesPerFrame());
    const bool ok = Seek(f, layout.dataOffset + from * layout.BytesPerFrame()) &&
                    std::fread(raw.data(), 1, raw.size(), f) == raw.size();
    std::fclose(f);
    if (ok) DecodeWavFrames(layout, raw.data(), count, left, right);
    return ok;
}

} // namespace

std::shared_ptr<TakeStream> TakeStream::Open(const std::filesystem::path& file, std::string& error) {
    std::shared_ptr<TakeStream> s(new TakeStream());
    if (!ReadWavLayout(file, s->layout_, error)) return nullptr;
    s->path_ = file;
    s->chunkCount_ = static_cast<std::size_t>((s->layout_.frames + kChunkFrames - 1) / kChunkFrames);
    s->chunks_ = std::make_unique<std::atomic<float*>[]>(std::max<std::size_t>(s->chunkCount_, 1));
    for (std::size_t c = 0; c < s->chunkCount_; ++c) s->chunks_[c].store(nullptr);
    return s;
}

TakeStream::~TakeStream() {
    for (std::size_t c = 0; c < chunkCount_; ++c) delete[] chunks_[c].load();
}

bool TakeStream::Read(std::uint64_t from, std::uint32_t n, float* left, float* right) const noexcept {
    readers_.fetch_add(1); // Evict waits for this to drop back before freeing
    bool complete = true;
    const bool stereo = Channels() == 2;
    std::uint32_t i = 0;
    while (i < n) {
        const std::uint64_t at = from + i;
        if (at >= layout_.frames) {
            std::memset(left + i, 0, (n - i) * sizeof(float));
            std::memset(right + i, 0, (n - i) * sizeof(float));
            break;
        }
        const std::size_t c = static_cast<std::size_t>(at / kChunkFrames);
        const std::uint32_t off = static_cast<std::uint32_t>(at % kChunkFrames);
        const std::uint32_t len = static_cast<std::uint32_t>(
            std::min<std::uint64_t>({std::uint64_t{n - i}, std::uint64_t{kChunkFrames - off}, layout_.frames - at}));
        const float* p = chunks_[c].load(std::memory_order_acquire);
        if (p == nullptr) {
            std::memset(left + i, 0, len * sizeof(float));
            std::memset(right + i, 0, len * sizeof(float));
            complete = false;
        } else {
            std::memcpy(left + i, p + off, len * sizeof(float));
            std::memcpy(right + i, (stereo ? p + kChunkFrames : p) + off, len * sizeof(float));
        }
        i += len;
    }
    readers_.fetch_sub(1);
    if (!complete) misses_.fetch_add(1, std::memory_order_relaxed);
    return complete;
}

bool TakeStream::Load(std::uint64_t from, std::uint64_t n) {
    if (n == 0 || from >= layout_.frames) return true;
    std::lock_guard lock(loadMutex_);
    const std::size_t first = static_cast<std::size_t>(from / kChunkFrames);
    const std::size_t last = static_cast<std::size_t>(std::min(from + n - 1, layout_.frames - 1) / kChunkFrames);
    std::vector<std::uint8_t> raw;
    for (std::size_t c = first; c <= last; ++c) {
        if (chunks_[c].load(std::memory_order_acquire) != nullptr) continue;
        const std::uint64_t start = std::uint64_t{c} * kChunkFrames;
        const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(kChunkFrames, layout_.frames - start));
        auto* chunk = new float[std::size_t{kChunkFrames} * Channels()]();
        if (!ReadFrames(path_, layout_, start, count, raw, chunk, Channels() == 2 ? chunk + kChunkFrames : nullptr)) {
            delete[] chunk;
            return false;
        }
        chunks_[c].store(chunk, std::memory_order_release);
        loadedChunks_.fetch_add(1);
    }
    return true;
}

bool TakeStream::IsLoaded(std::uint64_t from, std::uint64_t n) const noexcept {
    if (n == 0 || from >= layout_.frames) return true;
    const std::size_t first = static_cast<std::size_t>(from / kChunkFrames);
    const std::size_t last = static_cast<std::size_t>(std::min(from + n - 1, layout_.frames - 1) / kChunkFrames);
    for (std::size_t c = first; c <= last; ++c) {
        if (chunks_[c].load(std::memory_order_acquire) == nullptr) return false;
    }
    return true;
}

bool TakeStream::ChunkLoaded(std::size_t chunk) const noexcept {
    return chunk < chunkCount_ && chunks_[chunk].load(std::memory_order_acquire) != nullptr;
}

void TakeStream::Evict(std::size_t chunk) {
    if (chunk >= chunkCount_) return;
    std::lock_guard lock(loadMutex_);
    float* p = chunks_[chunk].exchange(nullptr);
    if (p == nullptr) return;
    // A Read that picked up the pointer before the exchange is still counted
    // in readers_; once it drops to zero nobody can be using the old chunk.
    while (readers_.load() != 0) std::this_thread::yield();
    delete[] p;
    loadedChunks_.fetch_sub(1);
}

void TakeStream::ComputePeaks() {
    if (PeaksReady()) return;
    const std::uint64_t frames = layout_.frames;
    const std::size_t buckets = static_cast<std::size_t>(std::min<std::uint64_t>(2048, std::max<std::uint64_t>(frames, 1)));
    std::vector<std::pair<float, float>> peaks(buckets, {0.0f, 0.0f});
    constexpr std::size_t kBlock = 65536;
    std::vector<float> l(kBlock), r(kBlock);
    std::vector<std::uint8_t> raw;
    for (std::uint64_t at = 0; at < frames; at += kBlock) {
        const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(kBlock, frames - at));
        if (!ReadFrames(path_, layout_, at, count, raw, l.data(), r.data())) break;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t b = static_cast<std::size_t>((at + i) * buckets / frames);
            const float v = 0.5f * (l[i] + r[i]); // mono takes have r == l
            peaks[b].first = std::min(peaks[b].first, v);
            peaks[b].second = std::max(peaks[b].second, v);
        }
    }
    peaks_ = std::move(peaks);
    peaksReady_.store(true, std::memory_order_release);
}

// --- TakeStreamer ----------------------------------------------------------------

TakeStreamer::TakeStreamer(std::function<std::uint64_t()> position, std::function<bool()> playing,
                           std::function<void()> onChange)
    : position_(std::move(position)), playing_(std::move(playing)), onChange_(std::move(onChange)) {
    thread_ = std::thread([this] { Run(); });
}

TakeStreamer::~TakeStreamer() {
    quit_.store(true);
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void TakeStreamer::SetPlan(std::vector<StreamPlan> plans, bool loop, std::uint64_t loopStart, std::uint64_t loopEnd) {
    {
        std::lock_guard lock(mutex_);
        plans_ = std::move(plans);
        loop_ = loop;
        loopStart_ = loopStart;
        loopEnd_ = loopEnd;
        pending_ = true;
    }
    wake_.notify_all();
}

std::vector<TakeStreamer::Want> TakeStreamer::WantedAt(std::uint64_t position) const {
    std::lock_guard lock(mutex_);
    std::vector<Want> out;
    const std::uint64_t head = head_.load();
    const std::uint64_t ahead = lookahead_.load();
    // The transport's next `ahead` frames, following the loop.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> window; // [from, to)
    if (loop_ && loopEnd_ > loopStart_ && position < loopEnd_) {
        const std::uint64_t first = std::min(loopEnd_, position + ahead);
        window.emplace_back(position, first);
        const std::uint64_t rest = ahead - (first - position);
        if (rest > 0) window.emplace_back(loopStart_, std::min(loopEnd_, loopStart_ + rest));
    } else {
        window.emplace_back(position, position + ahead);
    }
    for (std::size_t i = 0; i < plans_.size(); ++i) {
        const StreamPlan& p = plans_[i];
        if (!p.stream) continue;
        for (const auto& [a, b] : window) {
            if (p.followsTransport) {
                out.push_back({i, a, b - a, true});
                continue;
            }
            for (const ScheduledAudio& r : p.regions) {
                const std::uint64_t from = std::max(a, r.start);
                const std::uint64_t to = std::min(b, r.end);
                if (from < to) out.push_back({i, r.sourceOffset + (from - r.start), to - from, true});
            }
        }
        // Every clip's start, so playing from it or wrapping into it never waits.
        if (p.followsTransport) out.push_back({i, 0, head, false});
        for (const ScheduledAudio& r : p.regions) {
            out.push_back({i, r.sourceOffset, std::min(head, r.end - r.start), false});
        }
    }
    // Urgent first.
    std::stable_sort(out.begin(), out.end(), [](const Want& x, const Want& y) { return x.urgent && !y.urgent; });
    return out;
}

void TakeStreamer::Service(std::uint64_t position) {
    std::vector<StreamPlan> plans;
    {
        std::lock_guard lock(mutex_);
        plans = plans_;
    }
    const std::vector<Want> wants = WantedAt(position);
    for (const Want& w : wants) {
        if (quit_.load()) return;
        if (w.plan < plans.size()) plans[w.plan].stream->Load(w.from, w.count);
    }

    // Over budget: free chunks nothing wants now (not ahead of the transport,
    // not a clip's start), until under it.
    std::uint64_t used = 0;
    for (const StreamPlan& p : plans) used += p.stream ? p.stream->LoadedBytes() : 0;
    if (used > budget_.load()) {
        std::vector<std::vector<bool>> needed(plans.size());
        for (std::size_t i = 0; i < plans.size(); ++i) {
            if (plans[i].stream) needed[i].assign(plans[i].stream->ChunkCount(), false);
        }
        for (const Want& w : wants) {
            if (w.plan >= plans.size() || w.count == 0 || !plans[w.plan].stream) continue;
            const std::uint64_t last = std::min(w.from + w.count - 1, plans[w.plan].stream->Frames() - 1);
            for (std::uint64_t c = w.from / TakeStream::kChunkFrames; c <= last / TakeStream::kChunkFrames; ++c) {
                if (c < needed[w.plan].size()) needed[w.plan][c] = true;
            }
        }
        for (std::size_t i = 0; i < plans.size() && used > budget_.load(); ++i) {
            TakeStream* s = plans[i].stream.get();
            if (s == nullptr) continue;
            for (std::size_t c = 0; c < s->ChunkCount() && used > budget_.load(); ++c) {
                if (!needed[i][c] && s->ChunkLoaded(c)) {
                    s->Evict(c);
                    used -= s->ChunkBytes();
                }
            }
        }
    }

    // Waveforms, once per take, after the audio it needs is in.
    bool peaksAdded = false;
    for (const StreamPlan& p : plans) {
        if (p.stream && !p.stream->PeaksReady()) {
            p.stream->ComputePeaks();
            peaksAdded = true;
        }
    }
    if (peaksAdded && onChange_) onChange_();
}

void TakeStreamer::Run() {
    while (!quit_.load()) {
        Service(position_());
        std::unique_lock lock(mutex_);
        if (playing_()) {
            // Keep up with the transport.
            wake_.wait_for(lock, std::chrono::milliseconds(10), [this] { return quit_.load(); });
        } else {
            // Stopped: nothing changes until the plan does or playback is about
            // to start (SetPlan and Prime wake this thread), so don't poll.
            wake_.wait_for(lock, std::chrono::seconds(1), [this] { return quit_.load() || pending_; });
        }
        pending_ = false;
    }
}

bool TakeStreamer::Prime(std::uint64_t position, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::vector<StreamPlan> plans;
    {
        std::lock_guard lock(mutex_);
        plans = plans_;
    }
    // Only what the first moments of playback need; the disk thread does the rest.
    const std::uint64_t soon = std::min<std::uint64_t>(lookahead_.load(), 48000);
    for (const Want& w : WantedAt(position)) {
        if (!w.urgent) continue;
        if (std::chrono::steady_clock::now() > deadline) return false;
        if (w.plan < plans.size()) plans[w.plan].stream->Load(w.from, std::min(w.count, soon));
    }
    {
        std::lock_guard lock(mutex_);
        pending_ = true;
    }
    wake_.notify_all();
    return true;
}

} // namespace rgsdaw::audio
