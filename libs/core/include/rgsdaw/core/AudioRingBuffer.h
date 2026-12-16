#pragma once
// Lock-free single-producer single-consumer ring of audio samples.
//
// Memory is allocated once, in the constructor (never on the audio thread).
// After that, Write and Read never block, allocate or lock, and copy as many
// samples as fit. Used for disk streaming: a worker thread keeps it filled
// ahead of time and the audio thread drains it.

#include "rgsdaw/core/Realtime.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>

namespace rgsdaw::core {

class AudioRingBuffer {
public:
    // Capacity is rounded up to a power of two.
    explicit AudioRingBuffer(std::size_t minimumCapacity)
        : capacity_(RoundUpToPowerOfTwo(std::max<std::size_t>(minimumCapacity, 2))),
          mask_(capacity_ - 1),
          samples_(std::make_unique<float[]>(capacity_)) {}

    AudioRingBuffer(const AudioRingBuffer&) = delete;
    AudioRingBuffer& operator=(const AudioRingBuffer&) = delete;

    std::size_t Capacity() const noexcept { return capacity_; }

    // Producer only. Returns how many samples were written (may be fewer than count).
    std::size_t Write(const float* source, std::size_t count) noexcept RGSDAW_NONBLOCKING {
        const std::size_t write = writeIndex_.load(std::memory_order_relaxed);
        const std::size_t read = readIndex_.load(std::memory_order_acquire);
        const std::size_t n = std::min(count, capacity_ - (write - read));
        CopyIn(write, source, n);
        writeIndex_.store(write + n, std::memory_order_release);
        return n;
    }

    // Consumer only. Returns how many samples were read (may be fewer than count).
    std::size_t Read(float* destination, std::size_t count) noexcept RGSDAW_NONBLOCKING {
        const std::size_t read = readIndex_.load(std::memory_order_relaxed);
        const std::size_t write = writeIndex_.load(std::memory_order_acquire);
        const std::size_t n = std::min(count, write - read);
        CopyOut(read, destination, n);
        readIndex_.store(read + n, std::memory_order_release);
        return n;
    }

    // Exact from the producer's side for writable, consumer's side for readable.
    std::size_t AvailableToRead() const noexcept {
        return writeIndex_.load(std::memory_order_acquire) - readIndex_.load(std::memory_order_acquire);
    }
    std::size_t AvailableToWrite() const noexcept { return capacity_ - AvailableToRead(); }

private:
    static std::size_t RoundUpToPowerOfTwo(std::size_t value) noexcept {
        std::size_t result = 1;
        while (result < value) {
            result <<= 1;
        }
        return result;
    }

    void CopyIn(std::size_t index, const float* source, std::size_t n) noexcept RGSDAW_NONBLOCKING {
        const std::size_t start = index & mask_;
        const std::size_t first = std::min(n, capacity_ - start);
        std::memcpy(samples_.get() + start, source, first * sizeof(float));
        std::memcpy(samples_.get(), source + first, (n - first) * sizeof(float));
    }

    void CopyOut(std::size_t index, float* destination, std::size_t n) const noexcept RGSDAW_NONBLOCKING {
        const std::size_t start = index & mask_;
        const std::size_t first = std::min(n, capacity_ - start);
        std::memcpy(destination, samples_.get() + start, first * sizeof(float));
        std::memcpy(destination + first, samples_.get(), (n - first) * sizeof(float));
    }

    const std::size_t capacity_;
    const std::size_t mask_;
    std::unique_ptr<float[]> samples_;
    alignas(kCacheLineSize) std::atomic<std::size_t> writeIndex_{0};
    alignas(kCacheLineSize) std::atomic<std::size_t> readIndex_{0};
};

} // namespace rgsdaw::core
