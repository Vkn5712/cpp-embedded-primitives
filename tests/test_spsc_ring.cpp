#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <thread>

#include "ep/spsc_ring.hpp"

namespace {

TEST(SpscRing, StartsEmptyAndHoldsExactlyCapacityItems) {
    ep::SpscRing<int, 4> ring;
    int out = 0;
    EXPECT_FALSE(ring.try_pop(out));
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(ring.try_push(i));
    }
    EXPECT_FALSE(ring.try_push(99));          // full: all 4 slots usable, none wasted
    EXPECT_EQ(ring.size_approx(), 4u);
}

TEST(SpscRing, IsFirstInFirstOutAcrossWrapAround) {
    ep::SpscRing<int, 4> ring;
    int expected = 0;
    int next = 0;
    for (int round = 0; round < 100; ++round) {   // indices wrap the 4 slots 50+ times
        while (ring.try_push(next)) {
            ++next;
        }
        for (int i = 0; i < 3; ++i) {
            auto v = ring.try_pop();
            ASSERT_TRUE(v.has_value());
            EXPECT_EQ(*v, expected++);
        }
    }
}

TEST(SpscRing, MovesMoveOnlyTypes) {
    ep::SpscRing<std::unique_ptr<int>, 2> ring;
    ASSERT_TRUE(ring.try_push(std::make_unique<int>(7)));
    std::unique_ptr<int> out;
    ASSERT_TRUE(ring.try_pop(out));
    EXPECT_EQ(*out, 7);
}

TEST(SpscRing, HeadAndTailSitOnDifferentCacheLines) {
    EXPECT_GE(sizeof(ep::SpscRing<char, 2>), 4 * ep::kCacheLine);
    EXPECT_EQ(alignof(ep::SpscRing<char, 2>), ep::kCacheLine);
}

// Two threads, millions of items through a small ring: every item arrives once, in order.
// Run under ThreadSanitizer in CI, which would report a missing acquire/release.
TEST(SpscRing, ConcurrentProducerAndConsumerKeepOrder) {
    constexpr std::uint64_t kItems = 2'000'000;
    ep::SpscRing<std::uint64_t, 64> ring;
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kItems; ++i) {
            while (!ring.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });
    std::uint64_t expected = 0;
    std::uint64_t value = 0;
    while (expected < kItems) {
        if (ring.try_pop(value)) {
            ASSERT_EQ(value, expected) << "out of order or lost";
            ++expected;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();
    EXPECT_FALSE(ring.try_pop(value));
}

// Payloads bigger than one word: a torn read would show up as mismatched halves.
TEST(SpscRing, ConcurrentLargeItemsArriveWhole) {
    struct Big {
        std::uint64_t a = 0, b = 0, c = 0, d = 0;
    };
    constexpr std::uint64_t kItems = 300'000;
    ep::SpscRing<Big, 16> ring;
    std::thread producer([&] {
        for (std::uint64_t i = 1; i <= kItems; ++i) {
            while (!ring.try_push(Big{i, i * 2, i * 3, ~i})) {
                std::this_thread::yield();
            }
        }
    });
    for (std::uint64_t i = 1; i <= kItems;) {
        Big big;
        if (ring.try_pop(big)) {
            ASSERT_EQ(big.a, i);
            ASSERT_EQ(big.b, i * 2);
            ASSERT_EQ(big.c, i * 3);
            ASSERT_EQ(big.d, ~i);
            ++i;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();
}

}  // namespace
