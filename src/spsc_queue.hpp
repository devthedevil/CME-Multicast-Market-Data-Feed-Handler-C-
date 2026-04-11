#pragma once

// Lock-free Single-Producer Single-Consumer queue.
//
// Design:
//  - Monotonically increasing 64-bit indices; masked to array position.
//  - Producer and consumer indices on separate cache lines to eliminate
//    false sharing.
//  - Only acquire/release atomics; no sequential-consistency overhead.
//  - Zero heap allocation: fixed-size array embedded in the struct.

#include "common.hpp"
#include <atomic>
#include <cstddef>
#include <type_traits>
#include <utility>

template<typename T, size_t N>
class SPSCQueue {
    static_assert(N > 1 && (N & (N - 1)) == 0, "N must be a power of 2");
    static constexpr uint64_t MASK = N - 1;

    // Producer state – written by producer, read by consumer (acquire)
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> write_{0};

    // Consumer state – written by consumer, read by producer (acquire)
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> read_{0};

    // Underlying storage (no per-slot atomics – ownership transfers via head/tail)
    alignas(CACHE_LINE_SIZE) T slots_[N];

public:
    SPSCQueue() = default;

    // Non-copyable, non-movable (contains atomics and embedded array)
    SPSCQueue(const SPSCQueue&)            = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;

    // ── Producer ──────────────────────────────────────────────────────────────

    [[nodiscard]] bool push(const T& item) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        const uint64_t w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= N)
            return false;                        // full
        slots_[w & MASK] = item;
        write_.store(w + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool push(T&& item) noexcept(std::is_nothrow_move_assignable_v<T>) {
        const uint64_t w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= N)
            return false;
        slots_[w & MASK] = std::move(item);
        write_.store(w + 1, std::memory_order_release);
        return true;
    }

    // ── Consumer ──────────────────────────────────────────────────────────────

    [[nodiscard]] bool pop(T& out) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        if (write_.load(std::memory_order_acquire) == r)
            return false;                        // empty
        out = slots_[r & MASK];
        read_.store(r + 1, std::memory_order_release);
        return true;
    }

    // ── Observers (approximate – only safe for single-thread queries) ─────────

    [[nodiscard]] bool empty() const noexcept {
        return read_.load(std::memory_order_acquire)
            == write_.load(std::memory_order_acquire);
    }

    [[nodiscard]] size_t size() const noexcept {
        const uint64_t w = write_.load(std::memory_order_acquire);
        const uint64_t r = read_.load(std::memory_order_acquire);
        return static_cast<size_t>(w - r);
    }

    [[nodiscard]] static constexpr size_t capacity() noexcept { return N; }
};
