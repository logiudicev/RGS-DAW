#include "rgsdaw/core/AudioRingBuffer.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <thread>
#include <vector>

using rgsdaw::core::AudioRingBuffer;

TEST_SUITE("core/AudioRingBuffer") {

TEST_CASE("capacity rounds up to a power of two") {
    CHECK(AudioRingBuffer(1000).Capacity() == 1024);
    CHECK(AudioRingBuffer(1024).Capacity() == 1024);
    CHECK(AudioRingBuffer(0).Capacity() == 2);
}

TEST_CASE("writes and reads back the same samples") {
    AudioRingBuffer ring(8);
    const std::array<float, 3> in{0.25f, -0.5f, 1.0f};
    CHECK(ring.Write(in.data(), in.size()) == 3);
    CHECK(ring.AvailableToRead() == 3);
    std::array<float, 3> out{};
    CHECK(ring.Read(out.data(), out.size()) == 3);
    CHECK(out == in);
    CHECK(ring.AvailableToRead() == 0);
}

TEST_CASE("partial writes when full, partial reads when short") {
    AudioRingBuffer ring(4);
    const std::array<float, 6> in{1, 2, 3, 4, 5, 6};
    CHECK(ring.Write(in.data(), in.size()) == 4);
    CHECK(ring.AvailableToWrite() == 0);
    std::array<float, 6> out{};
    CHECK(ring.Read(out.data(), out.size()) == 4);
    CHECK(out[3] == 4.0f);
    CHECK(ring.Read(out.data(), 1) == 0);
}

TEST_CASE("data stays intact across the wrap point") {
    AudioRingBuffer ring(8);
    std::array<float, 6> chunk{};
    std::array<float, 6> out{};
    float next = 0.0f;
    float expected = 0.0f;
    bool intact = true;
    for (int round = 0; round < 100; ++round) {
        for (float& s : chunk) {
            s = next++;
        }
        REQUIRE(ring.Write(chunk.data(), chunk.size()) == chunk.size());
        REQUIRE(ring.Read(out.data(), out.size()) == out.size());
        for (const float s : out) {
            intact = intact && (s == expected++);
        }
    }
    CHECK(intact);
}

TEST_CASE("two threads stream 2 million samples without loss or reordering") {
    constexpr std::uint32_t kTotal = 2'000'000;
    AudioRingBuffer ring(4096);

    std::thread producer([&] {
        std::vector<float> block(333);
        std::uint32_t sent = 0;
        while (sent < kTotal) {
            const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(block.size()), kTotal - sent);
            for (std::uint32_t i = 0; i < n; ++i) {
                block[i] = static_cast<float>((sent + i) % 65536u);
            }
            std::uint32_t done = 0;
            while (done < n) {
                done += static_cast<std::uint32_t>(ring.Write(block.data() + done, n - done));
            }
            sent += n;
        }
    });

    std::vector<float> block(256);
    std::uint32_t received = 0;
    bool intact = true;
    while (received < kTotal) {
        const auto n = ring.Read(block.data(), block.size());
        for (std::size_t i = 0; i < n; ++i) {
            intact = intact && (block[i] == static_cast<float>((received + i) % 65536u));
        }
        received += static_cast<std::uint32_t>(n);
    }
    producer.join();
    CHECK(intact);
}

} // TEST_SUITE
