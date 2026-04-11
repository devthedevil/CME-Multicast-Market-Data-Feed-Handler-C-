#pragma once

// Lock-free L2 order book with seqlock-protected snapshots.
//
// Threading model:
//  - Single writer  (InstrumentHandler thread) calls apply_update().
//  - Any reader     calls snapshot() under seqlock to get a consistent copy.
//
// The hot path (apply_update) is:
//   two atomic stores + array shift in cache-resident arrays.
// No mutexes, no heap allocations, no dynamic containers.

#include "common.hpp"
#include "mdp3_types.hpp"
#include <atomic>
#include <algorithm>
#include <cstring>

struct PriceLevel {
    int64_t price{0};       // Fixed-point × 10^9
    int64_t qty{0};
    int32_t num_orders{0};
    int32_t pad{0};

    double price_d() const noexcept { return price / 1e9; }
};

class OrderBook {
public:
    struct Snapshot {
        PriceLevel bids[MAX_BOOK_DEPTH];
        PriceLevel asks[MAX_BOOK_DEPTH];
        int        bid_depth{0};
        int        ask_depth{0};
        uint64_t   last_update_ns{0};
        uint64_t   version{0};
    };

    OrderBook() noexcept {
        std::memset(bids_, 0, sizeof(bids_));
        std::memset(asks_, 0, sizeof(asks_));
    }

    // ── Writer API (called by InstrumentHandler, no lock needed) ──────────────

    void apply_update(const MDUpdate& u) noexcept {
        const bool is_bid = (u.entry_type == MDEntryType::Bid);

        // Seqlock: mark as "write in progress" (odd version)
        const uint64_t v = version_.load(std::memory_order_relaxed);
        version_.store(v + 1, std::memory_order_release);

        switch (u.action) {
            case MDUpdateAction::New:
                do_new(is_bid, u.price_level, u.price, u.qty, u.num_orders);
                break;
            case MDUpdateAction::Change:
                do_change(is_bid, u.price_level, u.price, u.qty, u.num_orders);
                break;
            case MDUpdateAction::Delete:
                do_delete(is_bid, u.price_level);
                break;
            case MDUpdateAction::DeleteThru:
                do_delete_thru(is_bid, u.price_level);
                break;
            case MDUpdateAction::DeleteFrom:
                do_delete_from(is_bid, u.price_level);
                break;
            case MDUpdateAction::Overlay:
                do_change(is_bid, u.price_level, u.price, u.qty, u.num_orders);
                break;
        }
        last_update_ns_ = u.transact_time;

        // Seqlock: mark as "write complete" (even version)
        version_.store(v + 2, std::memory_order_release);
    }

    // Reset book (e.g., after snapshot recovery)
    void reset() noexcept {
        const uint64_t v = version_.load(std::memory_order_relaxed);
        version_.store(v + 1, std::memory_order_release);
        std::memset(bids_, 0, sizeof(bids_));
        std::memset(asks_, 0, sizeof(asks_));
        bid_depth_ = ask_depth_ = 0;
        last_update_ns_ = 0;
        version_.store(v + 2, std::memory_order_release);
    }

    // ── Reader API (lock-free seqlock snapshot, any thread) ───────────────────

    void snapshot(Snapshot& out) const noexcept {
        while (true) {
            const uint64_t v = version_.load(std::memory_order_acquire);
            if (v & 1) { cpu_relax(); continue; }  // writer active, retry

            std::memcpy(out.bids, bids_, sizeof(PriceLevel) * MAX_BOOK_DEPTH);
            std::memcpy(out.asks, asks_, sizeof(PriceLevel) * MAX_BOOK_DEPTH);
            out.bid_depth      = bid_depth_;
            out.ask_depth      = ask_depth_;
            out.last_update_ns = last_update_ns_;
            out.version        = v;

            // Ensure reads happened before re-checking version
            std::atomic_thread_fence(std::memory_order_acquire);
            if (version_.load(std::memory_order_relaxed) == v) break;  // consistent
        }
    }

    // Fast, unsafe accessors for the writer thread only (no seqlock overhead)
    int         bid_depth()   const noexcept { return bid_depth_; }
    int         ask_depth()   const noexcept { return ask_depth_; }
    const PriceLevel* bids()  const noexcept { return bids_; }
    const PriceLevel* asks()  const noexcept { return asks_; }
    uint64_t    last_update()  const noexcept { return last_update_ns_; }

    double best_bid() const noexcept {
        return bid_depth_ > 0 ? bids_[0].price_d() : 0.0;
    }
    double best_ask() const noexcept {
        return ask_depth_ > 0 ? asks_[0].price_d() : 0.0;
    }

private:
    // Seqlock version counter (even = quiescent, odd = write in progress)
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> version_{0};

    // Book data (only written by the single writer thread)
    PriceLevel bids_[MAX_BOOK_DEPTH]{};
    PriceLevel asks_[MAX_BOOK_DEPTH]{};
    int        bid_depth_{0};
    int        ask_depth_{0};
    uint64_t   last_update_ns_{0};

    // ── Private level operations ───────────────────────────────────────────────

    static void do_new(PriceLevel* lvls, int& depth,
                       uint8_t level, int64_t px, int64_t qty, int32_t orders) noexcept {
        if (level == 0) return;
        const int idx      = level - 1;
        const int new_depth = std::min(depth + 1, MAX_BOOK_DEPTH);
        // Shift existing levels downward (deeper)
        for (int i = new_depth - 1; i > idx; --i)
            lvls[i] = lvls[i - 1];
        lvls[idx] = {px, qty, orders, 0};
        depth = new_depth;
    }

    static void do_change(PriceLevel* lvls, int depth,
                          uint8_t level, int64_t px, int64_t qty, int32_t orders) noexcept {
        if (level == 0) return;
        const int idx = level - 1;
        if (idx >= depth) return;
        lvls[idx] = {px, qty, orders, 0};
    }

    static void do_delete(PriceLevel* lvls, int& depth, uint8_t level) noexcept {
        if (level == 0) return;
        const int idx = level - 1;
        if (idx >= depth) return;
        // Shift levels upward
        for (int i = idx; i < depth - 1; ++i)
            lvls[i] = lvls[i + 1];
        --depth;
    }

    static void do_delete_thru(PriceLevel* lvls, int& depth, uint8_t level) noexcept {
        // Remove the top `level` levels, collapse remainder to front
        const int remove = std::min((int)level, depth);
        const int remain = depth - remove;
        for (int i = 0; i < remain; ++i)
            lvls[i] = lvls[i + remove];
        depth = remain;
    }

    static void do_delete_from(PriceLevel* /*lvls*/, int& depth, uint8_t level) noexcept {
        // Truncate: keep only levels 1..(level-1)
        depth = std::min((int)(level - 1), depth);
    }

    // Dispatchers that pick the right side
    void do_new(bool is_bid, uint8_t lv, int64_t px, int64_t qty, int32_t ord) noexcept {
        if (is_bid) do_new(bids_, bid_depth_, lv, px, qty, ord);
        else        do_new(asks_, ask_depth_, lv, px, qty, ord);
    }
    void do_change(bool is_bid, uint8_t lv, int64_t px, int64_t qty, int32_t ord) noexcept {
        if (is_bid) do_change(bids_, bid_depth_, lv, px, qty, ord);
        else        do_change(asks_, ask_depth_, lv, px, qty, ord);
    }
    void do_delete(bool is_bid, uint8_t lv) noexcept {
        if (is_bid) do_delete(bids_, bid_depth_, lv);
        else        do_delete(asks_, ask_depth_, lv);
    }
    void do_delete_thru(bool is_bid, uint8_t lv) noexcept {
        if (is_bid) do_delete_thru(bids_, bid_depth_, lv);
        else        do_delete_thru(asks_, ask_depth_, lv);
    }
    void do_delete_from(bool is_bid, uint8_t lv) noexcept {
        if (is_bid) do_delete_from(bids_, bid_depth_, lv);
        else        do_delete_from(asks_, ask_depth_, lv);
    }
};
