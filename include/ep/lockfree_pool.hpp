// ep::LockFreePool: N objects' worth of storage, handed out and returned by any number of
// threads without locks, for example batches filled by one thread and freed by another.
//
// Free slots form a lock-free stack (Treiber stack) of indices. The classic bug in that design is
// ABA: thread 1 reads head = A and next = B, is paused; others pop A, pop B, push A; thread 1's
// compare-and-swap still sees A and installs B, which is now in use. Here the head carries a
// 32-bit counter next to the index, bumped on every change, so that compare-and-swap fails.
//
// The "next" links live in their own atomic array rather than inside the free blocks, so a reader
// of a slot that another thread just reused reads an atomic, not memory in use (no data race).
// Each slot also has an atomic in-use flag, which turns a double free into a reported error.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "ep/config.hpp"

namespace ep {

template <typename T, std::uint32_t N>
class LockFreePool {
    static_assert(N > 0 && N < UINT32_MAX, "1 to 2^32-2 slots");
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "needs a lock-free 64-bit compare-and-swap");

public:
    LockFreePool() noexcept {
        for (std::uint32_t i = 0; i < N; ++i) {
            next_[i].store(i + 1 < N ? i + 1 : kNil, std::memory_order_relaxed);
            in_use_[i].store(false, std::memory_order_relaxed);
        }
        head_.store(pack(0, 0), std::memory_order_release);
    }
    LockFreePool(const LockFreePool&) = delete;
    LockFreePool& operator=(const LockFreePool&) = delete;

    ~LockFreePool() {
        for (std::uint32_t i = 0; i < N; ++i) {
            if (in_use_[i].load(std::memory_order_relaxed)) {
                std::destroy_at(slot(i));
            }
        }
    }

    // Constructs a T in a free slot. nullptr when the pool is exhausted (never allocates).
    template <typename... Args>
    T* create(Args&&... args) {
        const std::uint32_t index = pop();
        if (index == kNil) {
            return nullptr;
        }
        T* object = ::new (static_cast<void*>(storage_[index].bytes)) T(std::forward<Args>(args)...);
        in_use_[index].store(true, std::memory_order_relaxed);
        in_flight_.fetch_add(1, std::memory_order_relaxed);
        return object;
    }

    // Destroys the object and returns its slot. False, and nothing happens, if the pointer is not
    // a live object from this pool (foreign pointer, pointer into the middle of a slot, double free).
    bool destroy(T* object) {
        const std::uint32_t index = index_of(object);
        if (index == kNil) {
            return false;
        }
        bool expected = true;
        if (!in_use_[index].compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
            return false;                                            // already free
        }
        std::destroy_at(object);
        in_flight_.fetch_sub(1, std::memory_order_relaxed);
        push(index);
        return true;
    }

    bool owns(const T* object) const noexcept { return index_of(object) != kNil; }
    std::uint32_t in_use() const noexcept { return in_flight_.load(std::memory_order_relaxed); }
    static constexpr std::uint32_t capacity() noexcept { return N; }

private:
    static constexpr std::uint32_t kNil = UINT32_MAX;

    struct Slot {
        alignas(T) unsigned char bytes[sizeof(T)];
    };

    static constexpr std::uint64_t pack(std::uint32_t tag, std::uint32_t index) noexcept {
        return (static_cast<std::uint64_t>(tag) << 32) | index;
    }
    static constexpr std::uint32_t index_part(std::uint64_t v) noexcept { return static_cast<std::uint32_t>(v); }
    static constexpr std::uint32_t tag_part(std::uint64_t v) noexcept { return static_cast<std::uint32_t>(v >> 32); }

    T* slot(std::uint32_t i) noexcept { return std::launder(reinterpret_cast<T*>(storage_[i].bytes)); }

    std::uint32_t index_of(const T* object) const noexcept {
        const auto p = reinterpret_cast<std::uintptr_t>(object);
        const auto begin = reinterpret_cast<std::uintptr_t>(storage_.data());
        const auto end = begin + sizeof(Slot) * N;
        if (p < begin || p >= end || (p - begin) % sizeof(Slot) != 0) {
            return kNil;
        }
        return static_cast<std::uint32_t>((p - begin) / sizeof(Slot));
    }

    std::uint32_t pop() noexcept {
        std::uint64_t old = head_.load(std::memory_order_acquire);
        for (;;) {
            const std::uint32_t index = index_part(old);
            if (index == kNil) {
                return kNil;
            }
            // May read a link that is being changed: it is atomic, and if it changed, so did the
            // tag, and the compare-and-swap below fails and retries.
            const std::uint32_t next = next_[index].load(std::memory_order_relaxed);
            if (head_.compare_exchange_weak(old, pack(tag_part(old) + 1, next),
                                            std::memory_order_acquire, std::memory_order_acquire)) {
                return index;
            }
        }
    }

    void push(std::uint32_t index) noexcept {
        std::uint64_t old = head_.load(std::memory_order_relaxed);
        do {
            next_[index].store(index_part(old), std::memory_order_relaxed);
        } while (!head_.compare_exchange_weak(old, pack(tag_part(old) + 1, index),
                                              std::memory_order_release, std::memory_order_relaxed));
    }

    alignas(kCacheLine) std::atomic<std::uint64_t> head_{0};
    alignas(kCacheLine) std::atomic<std::uint32_t> in_flight_{0};
    std::array<std::atomic<std::uint32_t>, N> next_{};
    std::array<std::atomic<bool>, N> in_use_{};
    std::array<Slot, N> storage_{};

};

}  // namespace ep
