#include "rgsdaw/core/SpscQueue.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <thread>

using rgsdaw::core::SpscQueue;

TEST_SUITE("core/SpscQueue") {

TEST_CASE("pushes and pops in order") {
    SpscQueue<int, 4> queue;
    CHECK(queue.TryPush(1));
    CHECK(queue.TryPush(2));
    int value = 0;
    REQUIRE(queue.TryPop(value));
    CHECK(value == 1);
    REQUIRE(queue.TryPop(value));
    CHECK(value == 2);
    CHECK_FALSE(queue.TryPop(value));
}

TEST_CASE("refuses to push when full and recovers after a pop") {
    SpscQueue<int, 4> queue;
    for (int i = 0; i < 4; ++i) {
        CHECK(queue.TryPush(i));
    }
    CHECK_FALSE(queue.TryPush(99));
    CHECK(queue.SizeApprox() == 4);
    int value = 0;
    REQUIRE(queue.TryPop(value));
    CHECK(value == 0);
    CHECK(queue.TryPush(4));
}

TEST_CASE("wraps around its storage many times") {
    SpscQueue<int, 2> queue;
    int value = 0;
    for (int i = 0; i < 1000; ++i) {
        REQUIRE(queue.TryPush(i));
        REQUIRE(queue.TryPop(value));
        CHECK(value == i);
    }
}

TEST_CASE("moves owning values through without copying") {
    SpscQueue<std::unique_ptr<int>, 2> queue;
    REQUIRE(queue.TryPush(std::make_unique<int>(7)));
    std::unique_ptr<int> out;
    REQUIRE(queue.TryPop(out));
    REQUIRE(out != nullptr);
    CHECK(*out == 7);
}

TEST_CASE("two threads pass a million values in order") {
    constexpr std::uint32_t kCount = 1'000'000;
    SpscQueue<std::uint32_t, 256> queue;

    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kCount;) {
            if (queue.TryPush(i)) {
                ++i;
            }
        }
    });

    std::uint32_t expected = 0;
    bool inOrder = true;
    while (expected < kCount) {
        std::uint32_t value = 0;
        if (queue.TryPop(value)) {
            inOrder = inOrder && (value == expected);
            ++expected;
        }
    }
    producer.join();
    CHECK(inOrder);
    CHECK(queue.SizeApprox() == 0);
}

} // TEST_SUITE
