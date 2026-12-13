# Embedded C/C++ primitives

[![ci](https://github.com/Vkn5712/cpp-embedded-primitives/actions/workflows/ci.yml/badge.svg)](https://github.com/Vkn5712/cpp-embedded-primitives/actions/workflows/ci.yml)

Four building blocks that embedded and edge software leans on, written from scratch in C99 and
C++20, tested under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer, and run on
x86-64 and ARM64. A small sensor pipeline ties them together.

| Component | Language | What it is for | Key point |
|---|---|---|---|
| [`ep_pool`](include/ep/pool.h) | C99 | Fixed-block memory pool | No `malloc` after start-up; O(1); catches double free, foreign and misaligned pointers; high-water mark for sizing |
| [`SpscRing`](include/ep/spsc_ring.hpp) | C++20 | One producer, one consumer, e.g. an interrupt handing samples to a task | Lock-free and wait-free; acquire/release ordering; indices on separate cache lines |
| [`LockFreePool`](include/ep/lockfree_pool.hpp) | C++20 | Objects created on one thread and freed on another | Treiber stack with a tagged head against the ABA problem; double-destroy detection |
| [`ThreadPool`](include/ep/thread_pool.hpp) | C++20 | Offloading work | Futures carry results and exceptions; bounded queue for backpressure; drain-then-join shutdown |

## The sensor pipeline

[`apps/sensor_pipeline.cpp`](apps/sensor_pipeline.cpp) is what these are for:

```
sensor thread --SpscRing<Sample>--> processing thread --LockFreePool<Batch>--> 3 ThreadPool workers
                                         |
                                         +--> event log (C ep_pool, 64 entries)
```

The sensor runs at a fixed rate and, like an interrupt handler, never blocks: if the ring is full
the sample is dropped and counted. The processing thread checks sequence numbers, measures
latency, logs spikes into a fixed-size pool and packs batches that workers analyse and free from
their own threads. Nothing allocates while it runs. `--check` makes it fail unless every sample
is accounted for (delivered + dropped = produced, gaps = drops, no reordering).

On a laptop (Windows, MSVC, 8 hardware threads), 50,000 samples a second for 2 seconds:

```
samples   produced 100000, delivered 100000, dropped 0 (0.00%), sequence gaps 0, out of order 0
latency   sensor to processing: p50 0.6 us, p99 20.6 us, p99.9 322.7 us, max 880.4 us
```

Then the same with 30 µs of work per sample, when the budget at 50 kHz is 20 µs:

```
samples   produced 100000, delivered 70162, dropped 29838 (29.84%), sequence gaps 29838, out of order 0
latency   sensor to processing: p50 123803.1 us, p99 124599.0 us, ...
check     every sample accounted for
```

That is what overload should look like. The consumer can handle about 33,000 samples a second,
so about a third are dropped (theory: 1 - 20/30 = 33%), at the sensor, counted, never blocking
it. Latency settles at about 124 ms: a full ring of 4,096 samples drained at about 33,000 per
second (Little's law). A bigger ring would not fix this; it would only add latency. The fix is a
faster consumer or a lower rate.

## Benchmark

[`bench/ring_bench.cpp`](bench/ring_bench.cpp): one thread hands 5 million 64-bit items to another,
through `SpscRing` and through a `std::deque` behind a `std::mutex` of the same capacity. Median of
5 runs.

| Machine | SpscRing | deque + mutex | Speed-up |
|---|---|---|---|
| Laptop, Windows, MSVC, 8 threads | 10.0 ns/item (100 M/s) | 146.7 ns/item (6.8 M/s) | 14.7x |
| GitHub runner, x86-64, GCC, 4 vCPUs | 33.3 ns/item (30 M/s) | 95.9 ns/item (10.4 M/s) | 2.9x |
| GitHub runner, ARM64 (native), GCC, 4 vCPUs | 12.9 ns/item (77.5 M/s) | 575.2 ns/item (1.7 M/s) | 44.6x |

Single runs (each the median of 5 repetitions), so treat them as rough. The ring's cost stays in
the same range everywhere; what swings is the mutex, whose cost under contention depends on the
core count, the cache layout and how the OS parks waiting threads. On ARM64 the same pipeline
also showed the tightest latency: p50 0.4 µs, p99.9 0.8 µs, max 78 µs at 50 kHz.

## Design notes

**SpscRing.** Capacity is a power of two, so the slot is `index & mask`. `head` and `tail` only
ever increase, so "full" is `tail - head == N` and all N slots are usable, with no sacrificial
empty slot. The producer writes the slot, then stores `tail` with release; the consumer loads
`tail` with acquire before reading the slot. That pairing is the whole correctness argument, and
the ThreadSanitizer job would report it if it were wrong. `head` and `tail` sit on separate
64-byte cache lines (no false sharing), and each side caches the other's index, so it only
touches the other core's cache line when the ring looks full or empty.

**LockFreePool and ABA.** Free slots are a lock-free stack of indices. In a naive version,
thread 1 reads head = A, next = B and is paused; others pop A, pop B and push A back; thread 1's
compare-and-swap still sees A and installs B, which is now in use. Here the 64-bit head holds a
32-bit index plus a 32-bit counter bumped on every change, so the stale compare-and-swap fails.
The "next" links are a separate atomic array instead of being stored inside free blocks, so a
reader racing with a reuse reads an atomic, not someone's live object. The stress test runs 8
threads through 16 slots and checks that no slot is ever handed to two threads at once.

**ep_pool (C).** Free blocks are a LIFO list, so the most recently freed and most likely cached
block is reused first. The list is kept outside the blocks, so writing past a block cannot
corrupt it. Pointer checks compare `uintptr_t` values, because comparing pointers into different
objects with `<` is undefined behaviour in C. `EP_POOL_DEFINE` declares all storage statically, and
`tests/pool_c_check.c` uses it from plain C99 the way firmware would.

**ThreadPool.** `std::packaged_task` is move-only and `std::function` needs a copyable target, so
tasks are held through `shared_ptr`. A task that throws does not kill its worker: the exception
travels to `future.get()`. With a bounded queue, `submit` waits and `try_submit` refuses, so
memory stays bounded under overload.

## Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# with sanitizers (GCC or Clang)
cmake -S . -B build-tsan -DEP_SANITIZE=thread && cmake --build build-tsan && ctest --test-dir build-tsan

# ARM64 cross-compile, tests under QEMU (needs g++-aarch64-linux-gnu and qemu-user)
cmake -S . -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake
cmake --build build-arm64 && ctest --test-dir build-arm64
```

On Windows, `build_msvc.bat` does the same with the Visual Studio Build Tools.

## Tests and CI

26 tests (GoogleTest, plus a plain-C check and a pipeline run): exhaustion, alignment, LIFO reuse,
every kind of bad free, FIFO order across wrap-around, move-only items, multi-million-item
two-thread transfers that would expose torn or reordered reads, an 8-thread ABA stress test,
cross-thread create/destroy, exceptions through futures, backpressure, and shutdown.

[CI](.github/workflows/ci.yml) builds with warnings as errors (`-Wall -Wextra -Wpedantic -Wconversion
-Wshadow ...`, MSVC `/W4`) and runs the tests:

| Job | Checks |
|---|---|
| GCC 14 (Release, Debug), Clang 18 | builds cleanly, tests pass |
| AddressSanitizer + UndefinedBehaviorSanitizer | no out-of-bounds, use-after-free, leaks or undefined behaviour |
| ThreadSanitizer | no data races in the ring, the pool, the thread pool or the pipeline |
| ARM64 under QEMU | cross-compiled with `aarch64-linux-gnu-g++`, every test run under emulation |
| MSVC | the same code on Windows |
| Benchmark | ring vs mutex and the pipeline, on x86-64 and on a native ARM64 runner |

## License

MIT
