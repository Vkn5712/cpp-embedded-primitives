#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "ep/lockfree_pool.hpp"

namespace {

struct Tracked {
    static inline std::atomic<int> alive{0};
    std::string name;
    explicit Tracked(std::string n) : name(std::move(n)) { alive.fetch_add(1); }
    ~Tracked() { alive.fetch_sub(1); }
};

TEST(LockFreePool, ConstructsAndDestroysObjectsInPlace) {
    {
        ep::LockFreePool<Tracked, 4> pool;
        Tracked* a = pool.create("a");
        Tracked* b = pool.create("b");
        ASSERT_NE(a, nullptr);
        EXPECT_EQ(a->name, "a");
        EXPECT_EQ(Tracked::alive.load(), 2);
        EXPECT_TRUE(pool.destroy(a));
        EXPECT_EQ(Tracked::alive.load(), 1);
        EXPECT_EQ(pool.in_use(), 1u);
        (void)b;   // left alive on purpose: the pool's destructor must destroy it
    }
    EXPECT_EQ(Tracked::alive.load(), 0);
}

TEST(LockFreePool, ExhaustsWithoutAllocating) {
    ep::LockFreePool<int, 3> pool;
    std::set<int*> got;
    for (int i = 0; i < 3; ++i) {
        got.insert(pool.create(i));
    }
    EXPECT_EQ(got.size(), 3u);
    EXPECT_EQ(pool.create(9), nullptr);
}

TEST(LockFreePool, RejectsForeignPointersAndDoubleDestroy) {
    ep::LockFreePool<std::uint64_t, 4> pool;
    std::uint64_t* p = pool.create(1u);
    std::uint64_t outside = 0;
    EXPECT_FALSE(pool.destroy(&outside));
    EXPECT_FALSE(pool.owns(&outside));
    EXPECT_TRUE(pool.owns(p));
    EXPECT_TRUE(pool.destroy(p));
    EXPECT_FALSE(pool.destroy(p)) << "double destroy must be refused";
    EXPECT_EQ(pool.in_use(), 0u);
}

// Many threads create and destroy as fast as they can. Each thread stamps its object with its id
// and checks the stamp is still there before destroying it: if the free stack ever handed the same
// slot to two threads (the ABA failure), another thread's stamp would show up.
TEST(LockFreePool, NoSlotIsEverHandedToTwoThreads) {
    struct Stamp {
        std::uint64_t owner;
        std::uint64_t check;
    };
    constexpr int kThreads = 8;
    constexpr int kRounds = 50'000;
    ep::LockFreePool<Stamp, 16> pool;          // fewer slots than threads x 2: heavy contention
    std::atomic<int> collisions{0};
    std::atomic<std::uint64_t> created{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const auto me = static_cast<std::uint64_t>(t);
            for (int r = 0; r < kRounds; ++r) {
                Stamp* s = pool.create(Stamp{me, ~me});
                if (s == nullptr) {
                    std::this_thread::yield();
                    continue;
                }
                created.fetch_add(1, std::memory_order_relaxed);
                if (r % 64 == 0) {
                    std::this_thread::yield();      // widen the window for another thread to collide
                }
                if (s->owner != me || s->check != ~me) {
                    collisions.fetch_add(1);
                }
                if (!pool.destroy(s)) {
                    collisions.fetch_add(1);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_EQ(collisions.load(), 0);
    EXPECT_EQ(pool.in_use(), 0u);
    EXPECT_GT(created.load(), static_cast<std::uint64_t>(kThreads) * kRounds / 2);
}

// Objects made on one thread and destroyed on another: the producer/consumer hand-off the
// sensor pipeline does.
TEST(LockFreePool, CrossThreadCreateAndDestroy) {
    ep::LockFreePool<std::uint64_t, 8> pool;
    std::atomic<std::uint64_t*> mailbox{nullptr};
    constexpr std::uint64_t kItems = 100'000;
    std::thread consumer([&] {
        for (std::uint64_t i = 0; i < kItems; ++i) {
            std::uint64_t* p = nullptr;
            while ((p = mailbox.exchange(nullptr, std::memory_order_acquire)) == nullptr) {
                std::this_thread::yield();
            }
            EXPECT_EQ(*p, i);
            EXPECT_TRUE(pool.destroy(p));
        }
    });
    for (std::uint64_t i = 0; i < kItems; ++i) {
        std::uint64_t* p = nullptr;
        while ((p = pool.create(i)) == nullptr) {
            std::this_thread::yield();
        }
        while (mailbox.load(std::memory_order_relaxed) != nullptr) {
            std::this_thread::yield();
        }
        mailbox.store(p, std::memory_order_release);
    }
    consumer.join();
    EXPECT_EQ(pool.in_use(), 0u);
}

}  // namespace
