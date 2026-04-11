#pragma once

// Lock-free ring buffer for raw byte packets.
//
// Intended use: the UDP receive thread acquires a slot, calls recvfrom()
// directly into it (zero-copy), then commits.  A parser thread drains
// committed slots.
//
// Ownership protocol:
//  1. Producer calls write_slot()  → gets a writable pointer or nullptr if full.
//  2. Producer fills the memory and calls commit(actual_size).
//  3. Consumer calls read_slot()   → gets a read pointer + size, or nullptr.
//  4. Consumer calls consume()     → advances the read cursor.

#include "common.hpp"
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstring>

template<size_t SlotBytes, size_t N>
class RingBuffer {
    static_assert(N > 1 && (N & (N - 1)) == 0, "N must be a power of 2");
    static constexpr uint64_t MASK = N - 1;

    struct Slot {
        alignas(8) uint8_t data[SlotBytes];
        uint32_t  size{0};     // actual filled bytes
        uint32_t  pad{0};
    };

    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> write_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> read_{0};
    alignas(CACHE_LINE_SIZE) Slot slots_[N];

public:
    RingBuffer() = default;
    RingBuffer(const RingBuffer&) = delete;
    RingBuffer& operator=(const RingBuffer&) = delete;

    // ── Producer ──────────────────────────────────────────────────────────────

    // Returns pointer to writable buffer of size SlotBytes, or nullptr if full.
    [[nodiscard]] uint8_t* write_slot() noexcept {
        const uint64_t w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= N)
            return nullptr;
        return slots_[w & MASK].data;
    }

    // Call after filling write_slot(); actual_size must be <= SlotBytes.
    void commit(size_t actual_size) noexcept {
        const uint64_t w = write_.load(std::memory_order_relaxed);
        slots_[w & MASK].size = static_cast<uint32_t>(actual_size);
        write_.store(w + 1, std::memory_order_release);
    }

    // ── Consumer ──────────────────────────────────────────────────────────────

    // Returns {pointer, size} for the oldest slot, or {nullptr, 0} if empty.
    [[nodiscard]] const uint8_t* read_slot(size_t& out_size) const noexcept {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        if (write_.load(std::memory_order_acquire) == r) {
            out_size = 0;
            return nullptr;
        }
        const Slot& s = slots_[r & MASK];
        out_size = s.size;
        return s.data;
    }

    void consume() noexcept {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        read_.store(r + 1, std::memory_order_release);
    }

    // ── Helpers ───────────────────────────────────────────────────────────────

    [[nodiscard]] bool empty() const noexcept {
        return read_.load(std::memory_order_acquire)
            == write_.load(std::memory_order_acquire);
    }

    [[nodiscard]] size_t size() const noexcept {
        return static_cast<size_t>(
            write_.load(std::memory_order_acquire) -
            read_.load(std::memory_order_acquire));
    }

    static constexpr size_t slot_bytes() noexcept { return SlotBytes; }
    static constexpr size_t capacity()   noexcept { return N; }
};

// Convenience alias: default 1500-byte slots, 4096-slot buffer
using PacketRingBuffer = RingBuffer<MAX_UDP_PAYLOAD, RAW_RING_CAP>;
