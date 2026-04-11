#pragma once

// Sequence-number gap detection and recovery tracking.
//
// CME publishes A and B feeds (same content, different multicast groups).
// Each feed has its own monotonically increasing MsgSeqNum (resets on
// channel reset / weekly maintenance).
//
// Behaviour:
//  - First packet from a channel initialises expected_seq.
//  - In-order packet → OK.
//  - seq < expected   → DUPLICATE (already processed via other feed).
//  - seq > expected   → GAP; fires optional callback; advances expected.
//    In production, gap recovery = retransmit request or snapshot request.

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <atomic>
#include <cstdio>

struct GapRange {
    uint32_t channel_id;
    uint32_t from_seq;   // first missing sequence (inclusive)
    uint32_t to_seq;     // last  missing sequence (inclusive)
    uint32_t count() const noexcept { return to_seq - from_seq + 1; }
};

class GapDetector {
public:
    enum class Status { OK, Duplicate, Gap, Reset };
    using GapCallback = std::function<void(const GapRange&)>;

    GapDetector() = default;

    // Register callback invoked whenever a gap is detected.
    void set_gap_callback(GapCallback cb) { gap_cb_ = std::move(cb); }

    // Process an incoming packet sequence number for a given channel.
    Status process(uint32_t channel_id, uint32_t seq_num) noexcept {
        ++total_received_;

        auto& st = channels_[channel_id];

        if (!st.initialized) {
            st.expected = seq_num + 1;
            st.initialized = true;
            return Status::OK;
        }

        if (seq_num == st.expected) {
            ++st.expected;
            return Status::OK;
        }

        if (seq_num < st.expected) {
            ++total_duplicates_;
            return Status::Duplicate;
        }

        // seq_num > expected: gap
        ++total_gaps_;
        const GapRange gr{channel_id, st.expected, seq_num - 1};
        st.expected = seq_num + 1;

        if (gap_cb_) gap_cb_(gr);

        return Status::Gap;
    }

    // Force-reset a channel (called after a full snapshot is applied).
    void reset_channel(uint32_t channel_id, uint32_t next_expected) noexcept {
        auto& st = channels_[channel_id];
        st.expected    = next_expected;
        st.initialized = true;
    }

    // ── Statistics ─────────────────────────────────────────────────────────────
    uint64_t total_received()   const noexcept { return total_received_; }
    uint64_t total_duplicates() const noexcept { return total_duplicates_; }
    uint64_t total_gaps()       const noexcept { return total_gaps_; }

    void print_stats() const {
        std::printf("\n=== Gap Detector Stats ===\n");
        std::printf("  Received:   %llu\n",   (unsigned long long)total_received_);
        std::printf("  Gaps:       %llu\n",   (unsigned long long)total_gaps_);
        std::printf("  Duplicates: %llu\n",   (unsigned long long)total_duplicates_);
    }

private:
    struct ChannelState {
        uint32_t expected{0};
        bool     initialized{false};
    };

    std::unordered_map<uint32_t, ChannelState> channels_;
    GapCallback gap_cb_;

    uint64_t total_received_   {0};
    uint64_t total_duplicates_ {0};
    uint64_t total_gaps_       {0};
};
