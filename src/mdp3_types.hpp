#pragma once

// Simplified CME MDP 3.0 (SBE-encoded) wire types.
//
// Real MDP 3.0 uses SBE schema ID = 1, multiple template IDs.
// We model the subset needed for L2 incremental refresh.

#include <cstdint>

// ─── On-wire structures (packed, no padding) ──────────────────────────────────

// Every UDP datagram begins with this 12-byte header.
struct [[gnu::packed]] PacketHeader {
    uint32_t msg_seq_num;   // Channel sequence number (monotone, gaps = loss)
    uint64_t sending_time;  // Nanoseconds since epoch (exchange wall clock)
};

// Precedes every SBE message within the packet.
struct [[gnu::packed]] SBEHeader {
    uint16_t block_length;  // Root block size in bytes
    uint16_t template_id;   // Message type discriminant
    uint16_t schema_id;     // Always 1 for CME MDP 3.0
    uint16_t version;       // Schema version
};

// Incremental refresh template IDs we care about.
static constexpr uint16_t TMPL_INCREMENTAL_REFRESH  = 46;  // MDIncrementalRefreshBook32
static constexpr uint16_t TMPL_SNAPSHOT_FULL         = 38;  // MDSnapshotFullRefresh38
static constexpr uint16_t TMPL_HEARTBEAT             = 12;  // Heartbeat
static constexpr uint16_t TMPL_SECURITY_STATUS       = 30;  // SecurityStatus

// ─── Enumerations ─────────────────────────────────────────────────────────────

enum class MDUpdateAction : uint8_t {
    New        = 0,
    Change     = 1,
    Delete     = 2,
    DeleteThru = 3,   // Remove levels 1..N (top-of-book sweep)
    DeleteFrom = 4,   // Remove levels N..depth (deep clear)
    Overlay    = 5,   // Replace without shifting
};

enum class MDEntryType : uint8_t {
    Bid   = 0,
    Offer = 1,
    Trade = 2,
};

// ─── Per-entry incremental update payload ─────────────────────────────────────

// One price-level event extracted from a CME incremental refresh.
struct MDUpdate {
    uint64_t       transact_time;    // Exchange event time (ns since epoch)
    int64_t        price;            // Fixed-point: actual_price × 10^9
    int64_t        qty;              // Quantity (lots)
    uint32_t       rpt_seq;          // Per-instrument report sequence
    int32_t        num_orders;       // Aggregate order count at level
    uint8_t        price_level;      // 1-based depth (1 = best bid/ask)
    MDUpdateAction action;
    MDEntryType    entry_type;
    uint8_t        pad[1];
};
static_assert(sizeof(MDUpdate) == 40, "MDUpdate size check");

// ─── SPSC queue entry (one unit of work per instrument thread) ─────────────────

struct QueueEntry {
    MDUpdate update;
    uint64_t recv_ts;    // Monotonic ns when packet was received (latency start)
    uint32_t seq_num;    // Packet sequence for gap attribution
    uint32_t pad;
};
static_assert(sizeof(QueueEntry) == 56, "QueueEntry size check");

// ─── On-wire incremental refresh message (simplified SBE layout) ──────────────

struct [[gnu::packed]] IncrementalRefreshMsg {
    uint64_t transact_time;
    uint8_t  match_event_indicator;
    uint8_t  num_entries;            // Repeating group count
    // Followed by num_entries × MDIncrementalEntry
};

struct [[gnu::packed]] MDIncrementalEntry {
    int64_t        md_entry_px;      // Fixed-point price × 10^9
    int64_t        md_entry_size;    // Quantity
    uint32_t       security_id;
    uint32_t       rpt_seq;
    int32_t        number_of_orders;
    uint8_t        md_price_level;
    MDUpdateAction update_action;
    MDEntryType    entry_type;
    uint8_t        pad[1];
};

// Maximum entries we will encode in one simulated packet.
static constexpr int MAX_ENTRIES_PER_PKT = 8;

// Complete simulated UDP payload.
struct [[gnu::packed]] SimPacket {
    PacketHeader          pkt_hdr;
    SBEHeader             sbe_hdr;
    IncrementalRefreshMsg msg;
    MDIncrementalEntry    entries[MAX_ENTRIES_PER_PKT];
};
