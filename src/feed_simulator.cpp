#include "feed_simulator.hpp"

#include <cmath>
#include <cstring>
#include <cstdio>
#include <thread>
#include <chrono>
#include <algorithm>

// ── Defaults ──────────────────────────────────────────────────────────────────

std::vector<FeedSimulator::InstrumentDef> FeedSimulator::default_instruments() {
    return {
        {10001, "ES",  5100.00, 0.25, 0.5},   // S&P 500 E-mini
        {10002, "NQ",  18000.0, 0.25, 0.8},   // Nasdaq 100 E-mini
        {10003, "RTY", 2050.00, 0.10, 0.4},   // Russell 2000 E-mini
        {10004, "CL",  80.000,  0.01, 0.3},   // Crude Oil
        {10005, "GC",  2300.0,  0.10, 0.4},   // Gold
        {10006, "ZB",  116.00,  0.03125, 0.2},// 30Y T-Bond
        {10007, "ZN",  110.00,  0.015625,0.1},// 10Y T-Note
        {10008, "6E",  1.0850,  0.00005, 0.2},// Euro FX
        {10009, "6J",  0.0065,  0.0000005,0.1},// Japanese Yen
        {10010, "BTC", 65000.0, 5.0,     2.0},// Bitcoin (CME)
    };
}

// ── Constructor ───────────────────────────────────────────────────────────────

FeedSimulator::FeedSimulator(FeedHandler& handler,
                             std::vector<InstrumentDef> instruments,
                             Config cfg)
    : handler_(handler)
    , defs_(std::move(instruments))
    , cfg_(cfg)
{}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

void FeedSimulator::start() {
    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&FeedSimulator::run, this);
}

void FeedSimulator::stop() {
    running_.store(false, std::memory_order_release);
    if (thread_.joinable()) thread_.join();
}

// ── Book initialisation ───────────────────────────────────────────────────────

void FeedSimulator::init_book(InstrumentState& st) {
    const auto& def   = st.def;
    const double half  = 2.0 * def.tick_size;   // half-spread = 2 ticks
    st.fair_value      = def.init_price;
    st.depth           = std::min(10, MAX_BOOK_DEPTH);

    for (int i = 0; i < st.depth; ++i) {
        // Bids descend from best bid
        st.bids[i]     = st.fair_value - half - i * def.tick_size;
        // Asks ascend from best ask
        st.asks[i]     = st.fair_value + half + i * def.tick_size;
        st.bid_qtys[i] = 10LL * (1 + i);
        st.ask_qtys[i] = 10LL * (1 + i);
    }
}

// ── Price-level update emission ───────────────────────────────────────────────

void FeedSimulator::emit_update(uint32_t security_id,
                                MDUpdateAction action,
                                MDEntryType    side,
                                uint8_t        level,
                                double         price,
                                int64_t        qty,
                                int32_t        orders,
                                uint64_t       transact_time,
                                uint64_t       recv_ts) {
    MDUpdate upd{};
    upd.transact_time = transact_time;
    upd.price         = static_cast<int64_t>(std::round(price * 1e9));
    upd.qty           = qty;
    upd.rpt_seq       = seq_;
    upd.num_orders    = orders;
    upd.price_level   = level;
    upd.action        = action;
    upd.entry_type    = side;

    handler_.submit_update(security_id, upd, recv_ts, seq_);
    ++upds_sent_;
}

// ── Per-instrument evolution and update generation ────────────────────────────

void FeedSimulator::evolve_and_emit(InstrumentState& st,
                                    std::mt19937_64& rng,
                                    std::normal_distribution<double>& ndist,
                                    uint64_t recv_ts) {
    const auto& def = st.def;
    const uint64_t transact_time = recv_ts;

    // Random walk: small or large move
    const double move = ndist(rng) * def.volatility * def.tick_size;
    st.fair_value += move;
    if (st.fair_value <= 0) st.fair_value = def.tick_size;  // floor at 0

    const double half = 2.0 * def.tick_size;

    // Choose a random event type
    std::uniform_int_distribution<int> event_dist(0, 5);
    const int event = event_dist(rng);

    std::uniform_int_distribution<int>  level_dist(1, st.depth);
    std::uniform_int_distribution<int>  qty_dist(1, 50);
    const int level = level_dist(rng);
    const int idx   = level - 1;

    switch (event) {
    case 0:
    case 1: {
        // Change bid qty at random level (most common event)
        st.bid_qtys[idx] = qty_dist(rng) * 10;
        emit_update(def.security_id, MDUpdateAction::Change, MDEntryType::Bid,
                    static_cast<uint8_t>(level),
                    st.bids[idx], st.bid_qtys[idx], 1, transact_time, recv_ts);
        break;
    }
    case 2:
    case 3: {
        // Change ask qty at random level
        st.ask_qtys[idx] = qty_dist(rng) * 10;
        emit_update(def.security_id, MDUpdateAction::Change, MDEntryType::Offer,
                    static_cast<uint8_t>(level),
                    st.asks[idx], st.ask_qtys[idx], 1, transact_time, recv_ts);
        break;
    }
    case 4: {
        // Best bid/ask price move (reprice top of book)
        st.bids[0] = st.fair_value - half;
        st.asks[0] = st.fair_value + half;
        emit_update(def.security_id, MDUpdateAction::Change, MDEntryType::Bid,
                    1, st.bids[0], st.bid_qtys[0], 1, transact_time, recv_ts);
        emit_update(def.security_id, MDUpdateAction::Change, MDEntryType::Offer,
                    1, st.asks[0], st.ask_qtys[0], 1, transact_time, recv_ts);
        break;
    }
    case 5: {
        // Insert new best bid (push old levels down), then reprice
        if (st.depth < MAX_BOOK_DEPTH) ++st.depth;
        // Shift bids down
        for (int i = st.depth - 1; i > 0; --i) {
            st.bids[i]     = st.bids[i-1];
            st.bid_qtys[i] = st.bid_qtys[i-1];
        }
        st.bids[0]     = st.fair_value - half;
        st.bid_qtys[0] = qty_dist(rng) * 10;
        emit_update(def.security_id, MDUpdateAction::New, MDEntryType::Bid,
                    1, st.bids[0], st.bid_qtys[0], 1, transact_time, recv_ts);
        break;
    }
    }
}

// ── Simulator thread ──────────────────────────────────────────────────────────

void FeedSimulator::run() {
    // Initialise per-instrument state
    std::vector<InstrumentState> states;
    states.reserve(defs_.size());
    for (const auto& def : defs_) {
        InstrumentState st{};
        st.def = def;
        init_book(st);
        states.push_back(st);
    }

    // Seed initial book (send New entries for all levels)
    {
        const uint64_t t0 = now_ns();
        for (auto& st : states) {
            for (int i = 0; i < st.depth; ++i) {
                emit_update(st.def.security_id, MDUpdateAction::New,
                            MDEntryType::Bid,   static_cast<uint8_t>(i+1),
                            st.bids[i], st.bid_qtys[i], 1, t0, t0);
                emit_update(st.def.security_id, MDUpdateAction::New,
                            MDEntryType::Offer, static_cast<uint8_t>(i+1),
                            st.asks[i], st.ask_qtys[i], 1, t0, t0);
                ++seq_;
            }
        }
    }

    // Determine inter-update interval (nanoseconds per aggregate update).
    // e.g. 500 000 upd/s  →  2 000 ns between loop iterations.
    const uint64_t interval_ns = cfg_.updates_per_sec > 0
        ? (1'000'000'000ULL / cfg_.updates_per_sec)
        : 1000ULL;

    // RNG
    std::mt19937_64 rng(0xDEADBEEF42ULL);
    std::normal_distribution<double> ndist(0.0, 1.0);
    std::uniform_real_distribution<double> loss_dist(0.0, 1.0);

    std::uniform_int_distribution<size_t> inst_dist(0, states.size() - 1);

    const uint64_t deadline =
        cfg_.run_duration_ns ? (now_ns() + cfg_.run_duration_ns) : UINT64_MAX;

    uint64_t next_wake = now_ns();

    while (running_.load(std::memory_order_acquire) && now_ns() < deadline) {
        const uint64_t recv_ts = now_ns();

        // Simulate packet loss: skip the submit but still increment seq
        ++seq_;
        ++pkts_sent_;

        if (loss_dist(rng) < cfg_.loss_rate) {
            // Packet "lost" – gap detector will fire on the next packet
            // We still advance the channel sequence without submitting.
            ++pkts_lost_;

            if (cfg_.verbose) {
                std::printf("[Sim] Dropped packet seq=%u\n", seq_);
            }
        } else {
            // Pick a random instrument and generate an update
            InstrumentState& st = states[inst_dist(rng)];
            evolve_and_emit(st, rng, ndist, recv_ts);

            // Also report this seq to the gap detector (simulates what the
            // MulticastReceiver would do)
            handler_.gap_detector().process(0, seq_);
        }

        // Throttle to target update rate
        next_wake += interval_ns;
        const uint64_t now = now_ns();
        if (next_wake > now) {
            const int64_t sleep_ns = static_cast<int64_t>(next_wake - now);
            if (sleep_ns > 500'000) {  // > 500 µs: use nanosleep (safe OS granularity)
                struct timespec req{};
                req.tv_sec  = sleep_ns / 1'000'000'000LL;
                req.tv_nsec = sleep_ns % 1'000'000'000LL;
                nanosleep(&req, nullptr);
            } else {
                // Spin for sub-500µs intervals (avoids OS scheduler jitter)
                while (now_ns() < next_wake) cpu_relax();
            }
        } else {
            // We're behind; reset next_wake to avoid cascading latency
            next_wake = now;
        }
    }

    if (cfg_.verbose) {
        std::printf("[Sim] Done. Sent %llu packets (%llu dropped), %llu updates.\n",
                    (unsigned long long)pkts_sent_,
                    (unsigned long long)pkts_lost_,
                    (unsigned long long)upds_sent_);
    }
}
