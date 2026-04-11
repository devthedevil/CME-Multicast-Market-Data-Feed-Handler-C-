#pragma once

// FeedHandler: top-level orchestrator.
//
// Responsibilities:
//   - Maintains a registry of security_id → InstrumentHandler.
//   - Exposes submit_update() which routes a parsed MDUpdate to the
//     correct instrument's SPSC queue (O(1) hash lookup, zero allocation).
//   - Owns the GapDetector for the receive-side channel state.
//   - Starts/stops all instrument threads.

#include "common.hpp"
#include "mdp3_types.hpp"
#include "gap_detector.hpp"
#include "instrument_handler.hpp"

#include <unordered_map>
#include <vector>
#include <memory>
#include <cstdio>
#include <string>
#include <stdexcept>

class FeedHandler {
public:
    FeedHandler() = default;
    ~FeedHandler() { stop(); }

    FeedHandler(const FeedHandler&)            = delete;
    FeedHandler& operator=(const FeedHandler&) = delete;

    // ── Instrument registry ───────────────────────────────────────────────────

    // Must be called before start(). Returns the internal index (for debugging).
    int register_instrument(uint32_t security_id, const std::string& symbol) {
        if (security_to_idx_.count(security_id))
            throw std::invalid_argument("Duplicate security_id");
        const int idx = static_cast<int>(handlers_.size());
        security_to_idx_[security_id] = idx;
        handlers_.push_back(std::make_unique<InstrumentHandler>(security_id, symbol));
        return idx;
    }

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    void start() {
        for (auto& h : handlers_) h->start();
    }

    void stop() {
        for (auto& h : handlers_) h->stop();
    }

    // ── Hot path: called from network/simulator thread ────────────────────────

    // Returns false if security_id is not registered or the queue was full.
    bool submit_update(uint32_t security_id, const MDUpdate& upd,
                       uint64_t recv_ts, uint32_t seq_num) noexcept {
        const auto it = security_to_idx_.find(security_id);
        if (it == security_to_idx_.end()) {
            ++unknown_instruments_;
            return false;
        }
        QueueEntry entry{upd, recv_ts, seq_num, 0};
        return handlers_[static_cast<size_t>(it->second)]->push(entry);
    }

    // ── Accessors ─────────────────────────────────────────────────────────────

    GapDetector&       gap_detector()       noexcept { return gap_detector_; }
    const GapDetector& gap_detector() const noexcept { return gap_detector_; }

    size_t num_instruments() const noexcept { return handlers_.size(); }

    InstrumentHandler* handler(int idx) noexcept {
        return (idx >= 0 && static_cast<size_t>(idx) < handlers_.size())
               ? handlers_[idx].get() : nullptr;
    }

    // ── Reporting ─────────────────────────────────────────────────────────────

    void print_stats() const {
        std::printf("\n╔══════════════════════════════════════════════════╗\n");
        std::printf("║       CME MDP 3.0 Feed Handler – Final Stats     ║\n");
        std::printf("╚══════════════════════════════════════════════════╝\n");

        uint64_t total_updates = 0;
        uint64_t total_drops   = 0;
        for (const auto& h : handlers_) {
            h->print_stats();
            total_updates += h->updates_processed();
            total_drops   += h->queue_drops();
        }

        gap_detector_.print_stats();

        std::printf("\n── Totals ──\n");
        std::printf("  Instruments     : %zu\n", handlers_.size());
        std::printf("  Total updates   : %llu\n", (unsigned long long)total_updates);
        std::printf("  Total drops     : %llu\n", (unsigned long long)total_drops);
        std::printf("  Unknown sec_ids : %llu\n", (unsigned long long)unknown_instruments_);
    }

private:
    std::unordered_map<uint32_t, int>                   security_to_idx_;
    std::vector<std::unique_ptr<InstrumentHandler>>     handlers_;
    GapDetector                                          gap_detector_;
    uint64_t                                             unknown_instruments_{0};
};
