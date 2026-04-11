#pragma once

// Nanosecond-resolution latency histogram with lock-free recording.
//
// Bucket layout: linear, 100 ns per bucket, 0–1 ms range (10 000 buckets).
// Overflow (>1 ms) falls into the last bucket and is separately tracked.
//
// Recording is wait-free: single fetch_add per sample.
// Percentile reads are approximate (snapshot of atomic counters).
//
// Typical usage:
//   LatencyHistogram hist;
//   uint64_t t0 = now_ns();
//   ...do_work()...
//   hist.record(now_ns() - t0);
//   hist.print("book_update");

#include "common.hpp"
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <limits>

class LatencyHistogram {
public:
    static constexpr uint64_t BUCKET_NS   = 100;      // 100 ns resolution
    static constexpr size_t   NUM_BUCKETS = 10000;    // 0 … 999 900 ns
    static constexpr uint64_t MAX_NS      = BUCKET_NS * NUM_BUCKETS;  // 1 ms

    LatencyHistogram() noexcept {
        for (auto& b : buckets_) b.store(0, std::memory_order_relaxed);
        total_  .store(0, std::memory_order_relaxed);
        total_ns_.store(0, std::memory_order_relaxed);
        min_ns_ .store(std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
        max_ns_ .store(0, std::memory_order_relaxed);
        overflow_.store(0, std::memory_order_relaxed);
    }

    // ── Hot path – called from instrument handler thread ──────────────────────

    void record(uint64_t latency_ns) noexcept {
        if (latency_ns >= MAX_NS) {
            overflow_.fetch_add(1, std::memory_order_relaxed);
        } else {
            buckets_[latency_ns / BUCKET_NS].fetch_add(1, std::memory_order_relaxed);
        }

        total_  .fetch_add(1,          std::memory_order_relaxed);
        total_ns_.fetch_add(latency_ns, std::memory_order_relaxed);

        // CAS-loop min/max update (rare contention on stats thread)
        uint64_t mn = min_ns_.load(std::memory_order_relaxed);
        while (latency_ns < mn &&
               !min_ns_.compare_exchange_weak(mn, latency_ns, std::memory_order_relaxed)) {}

        uint64_t mx = max_ns_.load(std::memory_order_relaxed);
        while (latency_ns > mx &&
               !max_ns_.compare_exchange_weak(mx, latency_ns, std::memory_order_relaxed)) {}
    }

    // ── Analysis ──────────────────────────────────────────────────────────────

    [[nodiscard]] uint64_t count()    const noexcept { return total_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t min_ns()   const noexcept { return min_ns_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t max_ns()   const noexcept { return max_ns_.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t overflow() const noexcept { return overflow_.load(std::memory_order_relaxed); }

    [[nodiscard]] double mean_ns() const noexcept {
        const uint64_t t = total_.load(std::memory_order_relaxed);
        return t ? static_cast<double>(total_ns_.load(std::memory_order_relaxed)) / t : 0.0;
    }

    // Returns the latency at which p% of samples are <= result.
    [[nodiscard]] uint64_t percentile(double p) const noexcept {
        const uint64_t tot = total_.load(std::memory_order_relaxed);
        if (tot == 0) return 0;

        const uint64_t target = static_cast<uint64_t>(std::ceil(tot * p / 100.0));
        uint64_t cum = 0;

        for (size_t i = 0; i < NUM_BUCKETS; ++i) {
            cum += buckets_[i].load(std::memory_order_relaxed);
            if (cum >= target)
                return (i + 1) * BUCKET_NS;
        }
        return MAX_NS;   // overflow bucket
    }

    void print(const char* label) const {
        const uint64_t n = count();
        if (n == 0) {
            std::printf("[%s] no samples recorded\n", label);
            return;
        }
        std::printf("\n┌─── Latency Report: %-30s ─────────────────┐\n", label);
        std::printf("│  Samples : %10llu    Overflow (>1ms): %llu\n",
                    (unsigned long long)n, (unsigned long long)overflow());
        std::printf("│  Min     : %10llu ns\n", (unsigned long long)min_ns());
        std::printf("│  Mean    : %10.1f ns\n", mean_ns());
        std::printf("│  p50     : %10llu ns\n", (unsigned long long)percentile(50.0));
        std::printf("│  p90     : %10llu ns\n", (unsigned long long)percentile(90.0));
        std::printf("│  p99     : %10llu ns\n", (unsigned long long)percentile(99.0));
        std::printf("│  p99.9   : %10llu ns\n", (unsigned long long)percentile(99.9));
        std::printf("│  p99.99  : %10llu ns\n", (unsigned long long)percentile(99.99));
        std::printf("│  Max     : %10llu ns\n", (unsigned long long)max_ns());
        std::printf("└───────────────────────────────────────────────────────────┘\n");
    }

    void reset() noexcept {
        for (auto& b : buckets_) b.store(0, std::memory_order_relaxed);
        total_  .store(0, std::memory_order_relaxed);
        total_ns_.store(0, std::memory_order_relaxed);
        min_ns_ .store(std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
        max_ns_ .store(0, std::memory_order_relaxed);
        overflow_.store(0, std::memory_order_relaxed);
    }

private:
    // Hot bucket array – keep on its own cache lines.
    // 10 000 × 8 bytes = 80 KB; fits in typical L2/L3 cache.
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> buckets_[NUM_BUCKETS];

    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> total_   {0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> total_ns_{0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> min_ns_  {std::numeric_limits<uint64_t>::max()};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> max_ns_  {0};
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> overflow_{0};
};
