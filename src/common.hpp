#pragma once

#include <cstdint>
#include <ctime>
#include <atomic>

// ─── Constants ────────────────────────────────────────────────────────────────
static constexpr size_t   CACHE_LINE_SIZE  = 64;
static constexpr size_t   MAX_INSTRUMENTS  = 256;
static constexpr size_t   QUEUE_CAPACITY   = 8192;   // per-instrument SPSC depth (power of 2)
static constexpr int      MAX_BOOK_DEPTH   = 32;     // price levels per side
static constexpr size_t   RAW_RING_CAP     = 4096;   // raw-packet ring buffer slots (power of 2)
static constexpr size_t   MAX_UDP_PAYLOAD  = 1500;   // MTU-safe receive buffer

// ─── High-resolution monotonic clock (nanoseconds) ───────────────────────────
[[nodiscard]] inline uint64_t now_ns() noexcept {
    struct timespec ts{};
#if defined(CLOCK_MONOTONIC_RAW)
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000ULL
         + static_cast<uint64_t>(ts.tv_nsec);
}

// TSC for lowest-overhead hot-path stamping (x86 only; fallback to mono clock)
#if defined(__x86_64__) || defined(_M_X64)
#  include <x86intrin.h>
[[nodiscard]] inline uint64_t rdtsc() noexcept { return __rdtsc(); }
#elif defined(__aarch64__)
[[nodiscard]] inline uint64_t rdtsc() noexcept {
    uint64_t val;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(val));
    return val;
}
#else
[[nodiscard]] inline uint64_t rdtsc() noexcept { return now_ns(); }
#endif

// Compiler/CPU pause hint to reduce spin-loop power consumption
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}
