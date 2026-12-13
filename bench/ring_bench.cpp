// Throughput of handing 64-bit items from one thread to another: ep::SpscRing against the
// obvious alternative, a std::deque behind a std::mutex. Same capacity, same spin-on-full/empty
// loop, so the difference is the queue. Median of 5 runs.
//   ring_bench [items]
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "ep/spsc_ring.hpp"

namespace {

constexpr std::size_t kCapacity = 1024;

class MutexQueue {
public:
    bool try_push(std::uint64_t v) {
        std::lock_guard lock(m_);
        if (q_.size() == kCapacity) return false;
        q_.push_back(v);
        return true;
    }
    bool try_pop(std::uint64_t& v) {
        std::lock_guard lock(m_);
        if (q_.empty()) return false;
        v = q_.front();
        q_.pop_front();
        return true;
    }

private:
    std::mutex m_;
    std::deque<std::uint64_t> q_;
};

template <typename Queue>
double run_once(std::uint64_t items) {
    auto q = std::make_unique<Queue>();
    const auto start = std::chrono::steady_clock::now();
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < items; ++i) {
            while (!q->try_push(i)) {
            }
        }
    });
    std::uint64_t sum = 0, v = 0;
    for (std::uint64_t got = 0; got < items;) {
        if (q->try_pop(v)) {
            sum += v;
            ++got;
        }
    }
    producer.join();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    if (sum != items * (items - 1) / 2) {
        std::fprintf(stderr, "checksum mismatch\n");
        std::exit(1);
    }
    return ns / static_cast<double>(items);
}

template <typename Queue>
double median_ns_per_item(std::uint64_t items) {
    std::vector<double> runs;
    for (int i = 0; i < 5; ++i) runs.push_back(run_once<Queue>(items));
    std::sort(runs.begin(), runs.end());
    return runs[2];
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint64_t items = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 5'000'000;
    const double ring = median_ns_per_item<ep::SpscRing<std::uint64_t, kCapacity>>(items);
    const double mutex = median_ns_per_item<MutexQueue>(items);
    std::printf("| Queue (capacity %zu, %llu items, %u hardware threads) | ns per item | million items/s |\n",
                kCapacity, static_cast<unsigned long long>(items), std::thread::hardware_concurrency());
    std::printf("|---|---|---|\n");
    std::printf("| ep::SpscRing (lock-free) | %.1f | %.1f |\n", ring, 1000.0 / ring);
    std::printf("| std::deque + std::mutex | %.1f | %.1f |\n", mutex, 1000.0 / mutex);
    std::printf("\nSpscRing is %.1fx faster here.\n", mutex / ring);
    return 0;
}
