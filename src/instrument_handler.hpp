#pragma once

// Per-instrument processing thread.
//
// Each handler owns:
//   - An SPSC queue fed by the network/simulator thread.
//   - An OrderBook that is rebuilt incrementally.
//   - Two LatencyHistograms:
//       book_latency : time to apply a single book update (µs-range).
//       e2e_latency  : time from packet receipt (recv_ts) to book updated.
//
// The thread spins on the SPSC queue with cpu_relax() to keep latency
// low without sacrificing full CPU cores to a busy-wait when idle, it
// yields to the OS after a configurable number of empty spins.

#include "common.hpp"
#include "mdp3_types.hpp"
#include "spsc_queue.hpp"
#include "order_book.hpp"
#include "latency_bench.hpp"

#include <thread>
#include <atomic>
#include <string>
#include <cstdint>
#include <cstdio>

class InstrumentHandler {
public:
    using Queue = SPSCQueue<QueueEntry, QUEUE_CAPACITY>;

    InstrumentHandler(uint32_t security_id, std::string symbol)
        : security_id_(security_id), symbol_(std::move(symbol)) {}

    ~InstrumentHandler() { stop(); }

    InstrumentHandler(const InstrumentHandler&)            = delete;
    InstrumentHandler& operator=(const InstrumentHandler&) = delete;

    // ── Producer API (called from network/simulator thread) ───────────────────

    // Returns false if queue is full (drop + increment counter).
    bool push(const QueueEntry& entry) noexcept {
        if (queue_.push(entry)) return true;
        drops_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    void start() {
        running_.store(true, std::memory_order_release);
        thread_ = std::thread(&InstrumentHandler::run, this);
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        if (thread_.joinable()) thread_.join();
    }

    // ── Accessors (safe from any thread via seqlock in OrderBook) ─────────────

    uint32_t    security_id()  const noexcept { return security_id_; }
    const char* symbol()       const noexcept { return symbol_.c_str(); }

    uint64_t updates_processed() const noexcept {
        return processed_.load(std::memory_order_relaxed);
    }
    uint64_t queue_drops() const noexcept {
        return drops_.load(std::memory_order_relaxed);
    }
    uint64_t gaps_seen() const noexcept {
        return gaps_.load(std::memory_order_relaxed);
    }

    // Get a consistent snapshot of the order book (seqlock, any thread)
    void book_snapshot(OrderBook::Snapshot& snap) const { book_.snapshot(snap); }

    const LatencyHistogram& book_latency() const noexcept { return book_lat_; }
    const LatencyHistogram& e2e_latency()  const noexcept { return e2e_lat_;  }

    void print_stats() const {
        std::printf("\n[%s | sec=%u]\n", symbol_.c_str(), security_id_);
        std::printf("  Processed : %llu  Drops : %llu  Gaps : %llu\n",
                    (unsigned long long)updates_processed(),
                    (unsigned long long)queue_drops(),
                    (unsigned long long)gaps_seen());
        // Print book top-of-book
        OrderBook::Snapshot snap;
        book_.snapshot(snap);
        if (snap.bid_depth > 0 || snap.ask_depth > 0) {
            std::printf("  BBO       : bid %.4f (qty %lld)  ask %.4f (qty %lld)\n",
                        snap.bid_depth > 0 ? snap.bids[0].price_d() : 0.0,
                        snap.bid_depth > 0 ? (long long)snap.bids[0].qty  : 0LL,
                        snap.ask_depth > 0 ? snap.asks[0].price_d() : 0.0,
                        snap.ask_depth > 0 ? (long long)snap.asks[0].qty  : 0LL);
            std::printf("  BidDepth  : %d  AskDepth : %d\n",
                        snap.bid_depth, snap.ask_depth);
        }
        book_lat_.print("book_update_ns");
        e2e_lat_ .print("e2e_recv_to_book_ns");
    }

private:
    void run() {
        QueueEntry entry{};
        static constexpr int SPIN_YIELD_THRESHOLD = 1000;
        int spins = 0;

        while (running_.load(std::memory_order_acquire)) {
            if (!queue_.pop(entry)) {
                ++spins;
                if (spins < SPIN_YIELD_THRESHOLD)
                    cpu_relax();
                else {
                    std::this_thread::yield();
                    spins = 0;
                }
                continue;
            }
            spins = 0;

            // ── Hot path: book update ─────────────────────────────────────────
            const uint64_t proc_start = now_ns();
            book_.apply_update(entry.update);
            const uint64_t proc_end   = now_ns();

            const uint64_t book_ns = proc_end - proc_start;
            const uint64_t e2e_ns  = proc_end - entry.recv_ts;

            book_lat_.record(book_ns);
            e2e_lat_ .record(e2e_ns);
            processed_.fetch_add(1, std::memory_order_relaxed);
        }

        // Drain remaining queue entries after stop() signal
        while (queue_.pop(entry)) {
            book_.apply_update(entry.update);
            processed_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    uint32_t    security_id_;
    std::string symbol_;

    alignas(CACHE_LINE_SIZE) Queue            queue_{};
    alignas(CACHE_LINE_SIZE) OrderBook        book_{};
    alignas(CACHE_LINE_SIZE) LatencyHistogram book_lat_{};
    alignas(CACHE_LINE_SIZE) LatencyHistogram e2e_lat_{};

    std::thread        thread_;
    std::atomic<bool>  running_{false};
    std::atomic<uint64_t> processed_{0};
    std::atomic<uint64_t> drops_    {0};
    std::atomic<uint64_t> gaps_     {0};
};
