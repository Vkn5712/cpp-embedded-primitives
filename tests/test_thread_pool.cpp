#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <vector>

#include "ep/thread_pool.hpp"

namespace {

using namespace std::chrono_literals;

TEST(ThreadPool, RunsTasksAndReturnsResults) {
    ep::ThreadPool pool(4);
    std::vector<std::future<int>> results;
    for (int i = 0; i < 100; ++i) {
        results.push_back(pool.submit([](int x) { return x * x; }, i));
    }
    for (int i = 0; i < 100; ++i) {
        EXPECT_EQ(results[static_cast<std::size_t>(i)].get(), i * i);
    }
}

TEST(ThreadPool, ExceptionsReachTheCaller) {
    ep::ThreadPool pool(2);
    auto f = pool.submit([]() -> int { throw std::runtime_error("sensor offline"); });
    EXPECT_THROW(
        {
            try {
                f.get();
            } catch (const std::runtime_error& e) {
                EXPECT_STREQ(e.what(), "sensor offline");
                throw;
            }
        },
        std::runtime_error);
    EXPECT_EQ(pool.submit([] { return 1; }).get(), 1) << "a throwing task must not kill its worker";
}

TEST(ThreadPool, ShutdownFinishesQueuedWorkThenRefusesMore) {
    std::atomic<int> done{0};
    ep::ThreadPool pool(2);
    for (int i = 0; i < 50; ++i) {
        pool.submit([&] {
            std::this_thread::sleep_for(1ms);
            done.fetch_add(1);
        });
    }
    pool.shutdown();
    EXPECT_EQ(done.load(), 50);
    EXPECT_THROW(pool.submit([] {}), std::runtime_error);
    pool.shutdown();   // idempotent
}

TEST(ThreadPool, BoundedQueueAppliesBackpressure) {
    ep::ThreadPool pool(1, /*max_queued=*/2);
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto blocker = pool.submit([gate] { gate.wait(); });   // occupies the only worker
    while (pool.pending() != 0) {
        std::this_thread::yield();                         // wait until the worker has taken it
    }
    auto a = pool.try_submit([] {});
    auto b = pool.try_submit([] {});
    auto c = pool.try_submit([] {});
    EXPECT_TRUE(a.has_value());
    EXPECT_TRUE(b.has_value());
    EXPECT_FALSE(c.has_value()) << "third task should be refused: queue holds 2";
    release.set_value();
    blocker.get();
    a->get();
    b->get();
}

TEST(ThreadPool, ZeroThreadsIsAnError) {
    EXPECT_THROW(ep::ThreadPool(0), std::invalid_argument);
}

}  // namespace
