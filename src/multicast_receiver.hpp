#pragma once

// UDP multicast receiver for CME MDP 3.0.
//
// On start(), spins a dedicated receive thread that:
//   1. Reads UDP datagrams via recvfrom().
//   2. Checks packet sequence via GapDetector.
//   3. Parses each MDIncrementalEntry.
//   4. Calls FeedHandler::submit_update() to route to per-instrument SPSC queue.
//
// Socket setup follows CME co-location guidelines:
//   - SO_RCVBUF enlarged (16 MB).
//   - IP_MULTICAST_LOOP disabled (suppress self-traffic).
//   - IP_ADD_MEMBERSHIP to join CME channel group.

#include "common.hpp"
#include "mdp3_types.hpp"
#include "gap_detector.hpp"
#include <string>
#include <thread>
#include <atomic>
#include <functional>
#include <cstdint>

// Callback signature used to deliver a parsed update upstream.
using UpdateCallback = std::function<bool(uint32_t security_id,
                                          const MDUpdate& upd,
                                          uint64_t recv_ts,
                                          uint32_t seq_num)>;

class MulticastReceiver {
public:
    struct Config {
        std::string group_addr  {"239.255.0.1"};  // CME channel A multicast group
        uint16_t    port        {10001};
        std::string iface_addr  {"0.0.0.0"};      // local NIC for IGMP join
        uint32_t    channel_id  {1};              // logical channel (for gap tracking)
    };

    explicit MulticastReceiver(Config cfg, GapDetector& gap_detector,
                               UpdateCallback on_update);
    ~MulticastReceiver();

    // Non-copyable
    MulticastReceiver(const MulticastReceiver&)            = delete;
    MulticastReceiver& operator=(const MulticastReceiver&) = delete;

    void start();   // spawns receive thread
    void stop();    // signals thread to exit and joins

    uint64_t packets_received() const noexcept { return packets_rx_; }
    uint64_t bytes_received()   const noexcept { return bytes_rx_;   }
    uint64_t parse_errors()     const noexcept { return parse_errs_; }

private:
    void recv_loop();
    bool open_socket();
    void close_socket();
    void parse_packet(const uint8_t* buf, size_t len, uint64_t recv_ts);

    Config            cfg_;
    GapDetector&      gap_detector_;
    UpdateCallback    on_update_;

    int               sock_{-1};
    std::thread       thread_;
    std::atomic<bool> running_{false};

    // Counters (updated only by recv_loop, read by stats thread — relaxed OK)
    uint64_t packets_rx_{0};
    uint64_t bytes_rx_  {0};
    uint64_t parse_errs_{0};
};
