// A small edge-device pipeline built from the primitives:
//
//   sensor thread --SpscRing<Sample>--> processing thread --LockFreePool<Batch>--> ThreadPool workers
//                                              |
//                                              +--> event log (C ep_pool, fixed size)
//
// The sensor produces samples at a fixed rate and must never block, like an interrupt handler:
// when the ring is full the sample is dropped and counted. The processing thread checks
// sequence numbers, measures sensor-to-processing latency, detects spikes into a fixed-size event
// log, and packs magnitudes into batches. Workers compute statistics on each batch and free it
// from their own thread. Nothing allocates while the pipeline runs.
//
//   sensor_pipeline [--rate HZ] [--seconds S] [--work-us US] [--check]
//     --work-us  simulated processing cost per sample, to show what overload looks like
//     --check    exit 1 unless every sample is accounted for (delivered + dropped = produced)
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ep/lockfree_pool.hpp"
#include "ep/pool.h"
#include "ep/spsc_ring.hpp"
#include "ep/thread_pool.hpp"

namespace {

using Clock = std::chrono::steady_clock;

struct Sample {
    std::uint64_t seq = 0;
    std::int64_t t_ns = 0;
    float ax = 0, ay = 0, az = 0;
};

constexpr std::size_t kBatchSize = 256;
struct Batch {
    std::uint64_t first_seq = 0;
    std::uint32_t count = 0;
    std::array<float, kBatchSize> magnitude{};
};

struct Event {
    std::uint64_t seq;
    float magnitude;
};

constexpr std::uint32_t kEventCapacity = 64;
EP_POOL_DEFINE(event_pool, sizeof(Event), kEventCapacity);

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

// xorshift: deterministic noise without the C library's global state.
struct Noise {
    std::uint32_t s = 2463534242u;
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s % 2001u) / 10000.0f - 0.1f;   // [-0.1, 0.1]
    }
};

void spin_for(std::chrono::nanoseconds d) {
    const auto until = Clock::now() + d;
    while (Clock::now() < until) {
    }
}

struct Options {
    double rate = 20000;
    double seconds = 2;
    double work_us = 0;
    bool check = false;
};

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&] {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", a.c_str());
                std::exit(2);
            }
            return std::atof(argv[++i]);
        };
        if (a == "--rate") o.rate = value();
        else if (a == "--seconds") o.seconds = value();
        else if (a == "--work-us") o.work_us = value();
        else if (a == "--check") o.check = true;
        else {
            std::fprintf(stderr, "usage: sensor_pipeline [--rate HZ] [--seconds S] [--work-us US] [--check]\n");
            std::exit(2);
        }
    }
    if (o.rate <= 0 || o.seconds <= 0 || o.work_us < 0) {
        std::fprintf(stderr, "rate and seconds must be positive\n");
        std::exit(2);
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    const Options opt = parse(argc, argv);
    const auto total = static_cast<std::uint64_t>(opt.rate * opt.seconds);
    const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 / opt.rate));

    static ep::SpscRing<Sample, 4096> ring;               // ~200 ms of buffering at 20 kHz
    static ep::LockFreePool<Batch, 8> batches;
    ep::ThreadPool workers(3, /*max_queued=*/8);
    if (ep_pool_init_static(event_pool) != EP_OK) {
        std::fprintf(stderr, "event pool init failed\n");
        return 1;
    }

    std::vector<std::uint32_t> latency_ns(total);         // allocated up front, not in the hot path
    std::atomic<bool> producer_done{false};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> batches_done{0};
    std::mutex stats_mutex;
    double sum_sq = 0, peak = 0;
    std::uint64_t stat_count = 0;

    std::thread sensor([&] {
        Noise noise;
        const auto start = Clock::now();
        for (std::uint64_t seq = 0; seq < total; ++seq) {
            const auto due = start + period * static_cast<std::int64_t>(seq);
            if (due - Clock::now() > std::chrono::microseconds(200)) {
                std::this_thread::sleep_until(due - std::chrono::microseconds(100));
            }
            while (Clock::now() < due) {
            }
            const double t = static_cast<double>(seq) / opt.rate;
            Sample s;
            s.seq = seq;
            s.ax = static_cast<float>(std::sin(2 * 3.14159265358979 * 5 * t)) + noise.next();
            s.ay = noise.next();
            s.az = 1.0f + noise.next() + (seq % 1000 == 999 ? 4.0f : 0.0f);   // a spike every 1000 samples
            s.t_ns = now_ns();
            if (!ring.try_push(s)) {
                dropped.fetch_add(1, std::memory_order_relaxed);             // never block the sensor
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::uint64_t delivered = 0, gaps = 0, out_of_order = 0, events = 0, events_lost = 0;
    std::uint64_t batch_waits = 0, submitted = 0;
    std::int64_t last_seq = -1;
    Batch* batch = nullptr;
    Event* event_log[kEventCapacity] = {};

    auto flush = [&] {
        if (batch == nullptr || batch->count == 0) return;
        Batch* b = batch;
        batch = nullptr;
        ++submitted;
        workers.submit([&, b] {
            double local_sq = 0, local_peak = 0;
            for (std::uint32_t i = 0; i < b->count; ++i) {
                local_sq += static_cast<double>(b->magnitude[i]) * b->magnitude[i];
                local_peak = std::max(local_peak, static_cast<double>(b->magnitude[i]));
            }
            {
                std::lock_guard lock(stats_mutex);
                sum_sq += local_sq;
                peak = std::max(peak, local_peak);
                stat_count += b->count;
            }
            batches.destroy(b);                                    // freed on a worker thread
            batches_done.fetch_add(1, std::memory_order_relaxed);
        });
    };

    Sample s;
    for (;;) {
        if (!ring.try_pop(s)) {
            if (producer_done.load(std::memory_order_acquire) && ring.size_approx() == 0) {
                if (!ring.try_pop(s)) break;
            } else {
                std::this_thread::yield();
                continue;
            }
        }
        const std::int64_t lat = now_ns() - s.t_ns;
        latency_ns[delivered++] = static_cast<std::uint32_t>(std::clamp<std::int64_t>(lat, 0, UINT32_MAX));
        const auto seq = static_cast<std::int64_t>(s.seq);
        if (seq <= last_seq) ++out_of_order;
        else gaps += static_cast<std::uint64_t>(seq - last_seq - 1);
        last_seq = seq;

        const float mag = std::sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
        if (mag > 3.0f) {
            ++events;
            auto* e = static_cast<Event*>(ep_pool_alloc(&event_pool));
            if (e == nullptr) {
                ++events_lost;                                     // log full: count, don't crash
            } else {
                *e = Event{s.seq, mag};
                event_log[event_pool.used - 1] = e;
            }
        }
        while (batch == nullptr && (batch = batches.create()) == nullptr) {
            ++batch_waits;                                         // all batches with the workers
            std::this_thread::yield();
        }
        if (batch->count == 0) batch->first_seq = s.seq;
        batch->magnitude[batch->count++] = mag;
        if (batch->count == kBatchSize) flush();
        if (opt.work_us > 0) spin_for(std::chrono::nanoseconds(static_cast<std::int64_t>(opt.work_us * 1000)));
    }
    flush();
    sensor.join();
    workers.shutdown();

    for (Event* e : event_log) {
        if (e != nullptr && ep_pool_free(&event_pool, e) != EP_OK) {
            std::fprintf(stderr, "event pool free failed\n");
            return 1;
        }
    }

    latency_ns.resize(delivered);
    auto pct = [&](double p) -> double {
        if (latency_ns.empty()) return 0;
        auto k = static_cast<std::size_t>(p * static_cast<double>(latency_ns.size() - 1));
        std::nth_element(latency_ns.begin(), latency_ns.begin() + static_cast<std::ptrdiff_t>(k), latency_ns.end());
        return latency_ns[k] / 1000.0;
    };
    const double p50 = pct(0.50), p99 = pct(0.99), p999 = pct(0.999);
    const double max_us = latency_ns.empty() ? 0 : *std::max_element(latency_ns.begin(), latency_ns.end()) / 1000.0;
    const std::uint64_t drops = dropped.load();

    std::printf("sensor_pipeline: %.0f Hz for %.1f s, %.1f us of work per sample\n", opt.rate, opt.seconds, opt.work_us);
    std::printf("  samples   produced %llu, delivered %llu, dropped %llu (%.2f%%), sequence gaps %llu, out of order %llu\n",
                static_cast<unsigned long long>(total), static_cast<unsigned long long>(delivered),
                static_cast<unsigned long long>(drops), total ? 100.0 * static_cast<double>(drops) / static_cast<double>(total) : 0.0,
                static_cast<unsigned long long>(gaps), static_cast<unsigned long long>(out_of_order));
    std::printf("  latency   sensor to processing: p50 %.1f us, p99 %.1f us, p99.9 %.1f us, max %.1f us\n", p50, p99, p999, max_us);
    std::printf("  events    %llu spikes detected, %llu not logged (log holds %u, high water %u)\n",
                static_cast<unsigned long long>(events), static_cast<unsigned long long>(events_lost),
                kEventCapacity, event_pool.high_water);
    std::printf("  batches   %llu submitted, %llu processed by 3 workers, waited for a free batch %llu times\n",
                static_cast<unsigned long long>(submitted), static_cast<unsigned long long>(batches_done.load()),
                static_cast<unsigned long long>(batch_waits));
    std::printf("  signal    RMS magnitude %.3f over %llu samples, peak %.3f\n",
                stat_count ? std::sqrt(sum_sq / static_cast<double>(stat_count)) : 0.0,
                static_cast<unsigned long long>(stat_count), peak);

    if (opt.check) {
        const bool ok = delivered + drops == total && gaps == drops && out_of_order == 0 &&
                        batches_done.load() == submitted && stat_count == delivered && batches.in_use() == 0;
        std::printf("  check     %s\n", ok ? "every sample accounted for" : "FAILED");
        return ok ? 0 : 1;
    }
    return 0;
}
