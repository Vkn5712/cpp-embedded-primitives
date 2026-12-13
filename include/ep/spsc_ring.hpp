// ep::SpscRing: a bounded, lock-free, wait-free queue for exactly one producer thread and one
// consumer thread, such as a sensor interrupt handing samples to a processing loop.
//
// - No allocation, no locks, no system calls: try_push and try_pop never block, so the
//   producer can run where blocking is not allowed and decide what to do when the queue is full.
// - Capacity is a power of two, so the slot is index & mask, and all Capacity slots are usable:
//   head and tail count up forever (64-bit, never wrap in practice) and full means tail-head == N.
// - Memory ordering: the producer writes the slot, then publishes tail with release; the consumer
//   reads tail with acquire before reading the slot (and the same in the other direction for
//   head), so a slot is never read before it is written or overwritten before it is read.
// - head and tail live on separate cache lines, so the two threads do not invalidate each
//   other's line on every operation (false sharing). Each side also keeps a cached copy of the
//   other side's index and only reloads it when the queue looks full or empty.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <utility>

#include "ep/config.hpp"

namespace ep {

template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static_assert(std::is_default_constructible_v<T>, "slots are default-constructed up front");
    static_assert(std::is_move_assignable_v<T>, "items are moved in and out of slots");

public:
    SpscRing() = default;
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    // Producer only. False when full; the item is not consumed.
    bool try_push(const T& item) { return emplace(item); }
    bool try_push(T&& item) { return emplace(std::move(item)); }

    // Consumer only. False when empty.
    bool try_pop(T& out) {
        const std::size_t head = head_.load(std::memory_order_relaxed);   // only we write head
        if (head == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);         // see the producer's writes
            if (head == cached_tail_) {
                return false;
            }
        }
        out = std::move(slots_[head & kMask]);
        head_.store(head + 1, std::memory_order_release);                 // slot may now be reused
        return true;
    }

    std::optional<T> try_pop() {
        T item;
        if (try_pop(item)) {
            return item;
        }
        return std::nullopt;
    }

    // Either thread. Exact only when the other side is idle.
    std::size_t size_approx() const noexcept {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return tail >= head ? tail - head : 0;
    }

private:
    template <typename U>
    bool emplace(U&& item) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);   // only we write tail
        if (tail - cached_head_ == Capacity) {
            cached_head_ = head_.load(std::memory_order_acquire);         // see the consumer's reads finish
            if (tail - cached_head_ == Capacity) {
                return false;
            }
        }
        slots_[tail & kMask] = std::forward<U>(item);
        tail_.store(tail + 1, std::memory_order_release);                 // publish the slot
        return true;
    }

    static constexpr std::size_t kMask = Capacity - 1;

    alignas(kCacheLine) std::atomic<std::size_t> head_{0};   // next slot to read; written by the consumer
    alignas(kCacheLine) std::size_t cached_tail_{0};         // consumer's copy of tail_
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};   // next slot to write; written by the producer
    alignas(kCacheLine) std::size_t cached_head_{0};         // producer's copy of head_
    alignas(kCacheLine) std::array<T, Capacity> slots_{};
};

}  // namespace ep
