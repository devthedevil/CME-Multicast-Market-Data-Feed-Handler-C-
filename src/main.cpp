// CME MDP 3.0 Multicast Feed Handler – demo entry point.
//
// Usage:
//   ./cme_feed_handler [--duration <seconds>] [--rate <updates/sec>]
//                      [--loss <fraction>] [--multicast] [--verbose]
//
// Default mode: internal simulation (no network required).
// --multicast: open a real UDP socket and join 239.255.0.1:10001.

#include "common.hpp"
#include "feed_handler.hpp"
#include "feed_simulator.hpp"
#include "multicast_receiver.hpp"

#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <chrono>
#include <atomic>

static std::atomic<bool> g_stop{false};

static void sigint_handler(int) { g_stop.store(true, std::memory_order_release); }

// ── Argument parsing ──────────────────────────────────────────────────────────

struct Args {
    uint64_t    duration_s   {10};
    uint64_t    rate         {200'000};  // updates/sec (aggregate)
    double      loss_rate    {0.002};    // 0.2%
    bool        use_multicast{false};
    bool        verbose      {false};
    std::string mc_group     {"239.255.0.1"};
    uint16_t    mc_port      {10001};
};

static Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--duration") && i+1 < argc)
            a.duration_s = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--rate") && i+1 < argc)
            a.rate = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--loss") && i+1 < argc)
            a.loss_rate = std::strtod(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--multicast"))
            a.use_multicast = true;
        else if (!std::strcmp(argv[i], "--verbose"))
            a.verbose = true;
        else if (!std::strcmp(argv[i], "--group") && i+1 < argc)
            a.mc_group = argv[++i];
        else if (!std::strcmp(argv[i], "--port") && i+1 < argc)
            a.mc_port = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
    }
    return a;
}

// ── Throughput ticker (prints periodic stats) ─────────────────────────────────

static void print_ticker(const FeedHandler& fh, uint64_t tick_interval_ms) {
    struct timespec req{};
    req.tv_nsec = static_cast<long>(tick_interval_ms * 1'000'000LL);

    uint64_t prev_total = 0;
    int tick = 0;

    while (!g_stop.load(std::memory_order_acquire)) {
        nanosleep(&req, nullptr);
        ++tick;

        uint64_t total = 0;
        for (size_t i = 0; i < fh.num_instruments(); ++i) {
            const auto* h = const_cast<FeedHandler&>(fh).handler(static_cast<int>(i));
            if (h) total += h->updates_processed();
        }

        const uint64_t delta = total - prev_total;
        const double rate_k = static_cast<double>(delta) /
                              static_cast<double>(tick_interval_ms) * 1000.0 / 1000.0;
        prev_total = total;

        if (tick % 5 == 0) {  // print header every 5 ticks
            std::printf("\n  %-6s  %-12s  %-12s  %-12s  %s\n",
                        "Tick", "Total Upds", "Rate (k/s)", "Gaps", "Dups");
        }
        std::printf("  %-6d  %-12llu  %-12.1f  %-12llu  %llu\n",
                    tick,
                    (unsigned long long)total,
                    rate_k,
                    (unsigned long long)fh.gap_detector().total_gaps(),
                    (unsigned long long)fh.gap_detector().total_duplicates());
        std::fflush(stdout);
    }
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main(int argc, char** argv) {
    const Args args = parse_args(argc, argv);

    std::signal(SIGINT,  sigint_handler);
    std::signal(SIGTERM, sigint_handler);

    std::printf("╔══════════════════════════════════════════════════════════╗\n");
    std::printf("║   CME MDP 3.0 Multicast Feed Handler  –  C++20          ║\n");
    std::printf("╚══════════════════════════════════════════════════════════╝\n");
    std::printf("  Mode      : %s\n",   args.use_multicast ? "MULTICAST UDP" : "SIMULATION");
    std::printf("  Duration  : %llu s\n", (unsigned long long)args.duration_s);
    std::printf("  Rate      : %llu upd/s\n", (unsigned long long)args.rate);
    std::printf("  Loss rate : %.3f%%\n", args.loss_rate * 100.0);
    std::printf("\n");

    // ── Build feed handler ────────────────────────────────────────────────────

    FeedHandler fh;

    // Register gap callback
    fh.gap_detector().set_gap_callback([](const GapRange& g) {
        std::printf("[GAP] channel=%u  seq %u..%u  (%u missing)\n",
                    g.channel_id, g.from_seq, g.to_seq, g.count());
        // In production: request retransmit or trigger snapshot recovery here
    });

    // Register instruments
    const auto instruments = FeedSimulator::default_instruments();
    for (const auto& inst : instruments) {
        fh.register_instrument(inst.security_id, inst.symbol);
    }
    std::printf("  Registered %zu instruments.\n", fh.num_instruments());

    // ── Start instrument handler threads ──────────────────────────────────────

    fh.start();
    std::printf("  Instrument handler threads started.\n");

    // ── Start data source ─────────────────────────────────────────────────────

    std::unique_ptr<FeedSimulator>    sim;
    std::unique_ptr<MulticastReceiver> mc_recv;

    if (args.use_multicast) {
        // Real UDP multicast mode
        MulticastReceiver::Config mc_cfg;
        mc_cfg.group_addr = args.mc_group;
        mc_cfg.port       = args.mc_port;
        mc_cfg.channel_id = 1;

        mc_recv = std::make_unique<MulticastReceiver>(
            mc_cfg,
            fh.gap_detector(),
            [&fh](uint32_t sec_id, const MDUpdate& upd,
                  uint64_t recv_ts, uint32_t seq) -> bool {
                return fh.submit_update(sec_id, upd, recv_ts, seq);
            }
        );
        mc_recv->start();
        std::printf("  Listening on %s:%u\n",
                    mc_cfg.group_addr.c_str(), mc_cfg.port);
    } else {
        // Internal simulation mode
        FeedSimulator::Config sim_cfg{};
        sim_cfg.updates_per_sec  = args.rate;
        sim_cfg.loss_rate        = args.loss_rate;
        sim_cfg.run_duration_ns  =
            args.duration_s ? (args.duration_s * 1'000'000'000ULL) : 0;
        sim_cfg.verbose          = args.verbose;

        sim = std::make_unique<FeedSimulator>(fh, instruments, sim_cfg);
        sim->start();
        std::printf("  Simulator started.\n");
    }

    // ── Periodic ticker thread ────────────────────────────────────────────────

    std::thread ticker([&fh]() { print_ticker(fh, 1000); });

    // ── Main wait loop ────────────────────────────────────────────────────────

    const uint64_t end_ns = args.duration_s
        ? (now_ns() + args.duration_s * 1'000'000'000ULL)
        : UINT64_MAX;

    while (!g_stop.load(std::memory_order_acquire) && now_ns() < end_ns) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    g_stop.store(true, std::memory_order_release);

    // ── Shutdown ──────────────────────────────────────────────────────────────

    std::printf("\n[Main] Shutting down...\n");

    if (sim)     sim->stop();
    if (mc_recv) mc_recv->stop();

    fh.stop();

    if (ticker.joinable()) ticker.join();

    // ── Final report ─────────────────────────────────────────────────────────

    fh.print_stats();

    if (sim) {
        std::printf("\n── Simulator Stats ──\n");
        std::printf("  Packets sent : %llu\n", (unsigned long long)sim->packets_sent());
        std::printf("  Packets lost : %llu  (%.3f%%)\n",
                    (unsigned long long)sim->packets_lost(),
                    sim->packets_sent() > 0
                        ? 100.0 * sim->packets_lost() / sim->packets_sent() : 0.0);
        std::printf("  Updates sent : %llu\n", (unsigned long long)sim->updates_sent());
    }

    return 0;
}
