#pragma once

// Market data simulator – generates realistic CME MDP 3.0-style incremental
// refresh events and injects them directly into a FeedHandler.
//
// Each simulated instrument:
//   - Has a "fair value" that executes a discretised Brownian motion.
//   - Maintains synthetic bid/ask levels (L2 depth up to 10 levels).
//   - Emits New / Change / Delete events matching CME update semantics.
//
// Gap simulation:
//   - Configurable packet-loss rate (default 0.1%).  Lost packets are
//     simply skipped (seq incremented without submit), causing the
//     GapDetector to fire.
//   - Configurable rate of synthetic "micro-bursts" to stress the SPSC
//     queue back-pressure logic.

#include "common.hpp"
#include "mdp3_types.hpp"
#include "feed_handler.hpp"

#include <thread>
#include <atomic>
#include <string>
#include <vector>
#include <random>
#include <cstdint>
#include <cstdio>

class FeedSimulator {
public:
    struct InstrumentDef {
        uint32_t    security_id;
        std::string symbol;
        double      init_price;   // Starting mid-price (USD)
        double      tick_size;    // Minimum price increment
        double      volatility;   // Std-dev of per-event price move (in ticks)
    };

    struct Config {
        uint64_t updates_per_sec{100'000};  // Target aggregate update rate
        double   loss_rate      {0.001};    // Fraction of packets to drop
        uint64_t run_duration_ns{0};        // 0 = run until stop() called
        bool     verbose        {false};
    };

    FeedSimulator(FeedHandler& handler,
                  std::vector<InstrumentDef> instruments,
                  Config cfg);

    ~FeedSimulator() { stop(); }

    FeedSimulator(const FeedSimulator&)            = delete;
    FeedSimulator& operator=(const FeedSimulator&) = delete;

    void start();
    void stop();

    uint64_t packets_sent()   const noexcept { return pkts_sent_; }
    uint64_t packets_lost()   const noexcept { return pkts_lost_; }
    uint64_t updates_sent()   const noexcept { return upds_sent_; }

    // Convenience: build a set of equity futures instruments for demos.
    static std::vector<InstrumentDef> default_instruments();

private:
    struct InstrumentState {
        InstrumentDef def;
        double        fair_value;           // Current mid in USD
        double        bids[MAX_BOOK_DEPTH]; // Synthetic bid prices (index 0 = best)
        double        asks[MAX_BOOK_DEPTH]; // Synthetic ask prices
        int64_t       bid_qtys[MAX_BOOK_DEPTH];
        int64_t       ask_qtys[MAX_BOOK_DEPTH];
        int           depth{5};
    };

    void run();
    void init_book(InstrumentState& st);
    void evolve_and_emit(InstrumentState& st, std::mt19937_64& rng,
                         std::normal_distribution<double>& ndist,
                         uint64_t recv_ts);
    void emit_update(uint32_t security_id, MDUpdateAction action,
                     MDEntryType side, uint8_t level,
                     double price, int64_t qty, int32_t orders,
                     uint64_t transact_time, uint64_t recv_ts);

    FeedHandler&               handler_;
    std::vector<InstrumentDef> defs_;
    Config                     cfg_;

    std::thread        thread_;
    std::atomic<bool>  running_{false};

    // Global packet sequence (shared across "channel 0" in simulation)
    uint32_t  seq_{1};

    uint64_t pkts_sent_{0};
    uint64_t pkts_lost_{0};
    uint64_t upds_sent_{0};
};
