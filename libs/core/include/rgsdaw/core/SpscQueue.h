#pragma once
// Fixed-capacity, lock-free, single-producer single-consumer queue.
//
// One thread pushes, one other thread pops. Neither ever blocks, allocates or
// takes a lock, so both ends are safe on the audio thread. Storage lives inside
// the object; capacity is fixed at compile time.
//
// Typical use: the UI thread hands a new render graph to the audio thread, and
// the audio thread hands the old one back to be freed off the audio thread.

#include "rgsdaw/core/Realtime.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <utility>

namespace rgsdaw::core {

template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two, at least 2");
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>,
                  "T must move without throwing (it moves on the audio thread)");
    static_assert(std::is_default_constructible_v<T>, "T must be default constructible");

public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    // Producer thread only. Returns false (and leaves value untouched) if full.
    bool TryPush(T&& value) noexcept RGSDAW_NONBLOCKING {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - headCache_ == Capacity) {
            headCache_ = head_.load(std::memory_order_acquire);
            if (tail - headCache_ == Capacity) {
                return false;
            }
        }
        slots_[tail & kMask] = std::move(value);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool TryPush(const T& value) noexcept RGSDAW_NONBLOCKING {
        T copy = value;
        return TryPush(std::move(copy));
    }

    // Consumer thread only. Returns false if empty.
    bool TryPop(T& out) noexcept RGSDAW_NONBLOCKING {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == tailCache_) {
            tailCache_ = tail_.load(std::memory_order_acquire);
            if (head == tailCache_) {
                return false;
            }
        }
        out = std::move(slots_[head & kMask]);
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Approximate when the other thread is active; exact when it isn't.
    std::size_t SizeApprox() const noexcept {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    // Producer-owned line: its index plus its cached view of the consumer.
    alignas(kCacheLineSize) std::atomic<std::size_t> tail_{0};
    std::size_t headCache_ = 0;

    // Consumer-owned line.
    alignas(kCacheLineSize) std::atomic<std::size_t> head_{0};
    std::size_t tailCache_ = 0;

    alignas(kCacheLineSize) std::array<T, Capacity> slots_{};
};

} // namespace rgsdaw::core
