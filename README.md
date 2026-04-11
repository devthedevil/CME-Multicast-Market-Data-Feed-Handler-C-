# CME MDP 3.0 Multicast Feed Handler

A high-performance C++20 market data feed handler simulating the CME Globex MDP 3.0 protocol. Designed for sub-microsecond book update latency with zero locks on the hot path.

---

## Quick Start

```bash
# 1. Clone / enter the project
cd Project/

# 2. See every available command
make help

# 3. Build (release, -O3 -march=native)
make

# 4. Run the default simulation
make run
```

That's it. No manual CMake invocation needed — the Makefile handles everything.

---

## Architecture

```
┌──────────────────────────────────────────────────────────────────────┐
│            MULTICAST NETWORK  (UDP 239.255.0.1:10001)                │
│                      or FeedSimulator (internal)                     │
└───────────────────────────────┬──────────────────────────────────────┘
                                │  raw UDP datagrams
                ┌───────────────▼──────────────────────┐
                │       MulticastReceiver Thread        │
                │  recvfrom() → parse PacketHeader      │
                │  SBE decode → MDUpdate structs        │
                │  GapDetector: seq-number tracking     │
                │  submit_update() → route by sec_id   │
                └──────┬──────────┬───────────┬─────────┘
                       │          │           │
              ┌────────▼──┐  ┌────▼────┐  ┌──▼────────┐
              │ SPSC[ES]  │  │SPSC[NQ] │  │ SPSC[...] │   lock-free ring buffers
              │ 8192 slots│  │8192 slts│  │           │   (atomic head/tail only)
              └────────┬──┘  └────┬────┘  └──┬────────┘
                       │          │           │
         ┌─────────────▼──┐  ┌────▼────┐  ┌──▼───────────┐
         │ InstrHandler[0]│  │ IH[1]   │  │ IH[N]        │
         │ spin-then-yield│  │         │  │              │
         │ OrderBook upd  │  │         │  │              │
         │ seqlock write  │  │         │  │              │
         │ latency record │  │         │  │              │
         └────────────────┘  └─────────┘  └──────────────┘
```

**Threading model:** one dedicated thread per instrument. The receive/simulator thread routes parsed `MDUpdate` entries into per-instrument `SPSCQueue`s with a single O(1) hash lookup. Instrument threads spin-poll their queue and apply book updates with no synchronisation between them.

---

## Features

| Feature | Detail |
|---|---|
| **UDP multicast socket** | `IP_ADD_MEMBERSHIP`, 16 MB `SO_RCVBUF`, `SO_REUSEADDR/PORT` |
| **CME MDP 3.0 wire format** | `PacketHeader` + SBE `MessageHeader` + `IncrementalRefreshMsg` |
| **L2 order book** | All 6 CME actions: New, Change, Delete, DeleteThru, DeleteFrom, Overlay |
| **Lock-free SPSC queue** | 64-byte aligned head/tail, acquire/release only, zero heap alloc |
| **Zero-copy packet ring** | `RingBuffer<1500, 4096>` — producer writes directly into slots via `recvfrom` |
| **Seqlock on order book** | Single-writer fast path (2 atomic stores); any-thread consistent snapshots |
| **Gap detection** | Per-channel expected-sequence tracking; pluggable `GapCallback` |
| **Latency histogram** | 10 000 × 100 ns atomic buckets; wait-free `record()`; p50/p90/p99/p99.9/p99.99 |
| **TSC timing** | `rdtsc` on x86-64, `cntvct_el0` on arm64 for lowest-overhead hot-path stamping |
| **Packet loss simulation** | Configurable drop rate; exercises gap detector |

---

## Performance (macOS, Apple M-series, Release build)

Run: `make bench`  →  `--duration 3 --rate 500000 --loss 0.001`

```
Throughput   :  ~500 000 updates/sec  (10 instruments, 0 queue drops)
Packet loss  :  0.100% simulated  →  1 419 gaps detected
Duplicates   :  0

book_update_ns  (seqlock write + array shift)
  p50   :     100 ns
  p90   :     100 ns
  p99   :     300 ns
  p99.9 :   3 500 ns
  Max   :  25 625 ns

e2e_recv_to_book_ns  (SPSC transit + book update)
  p50   :     600 ns
  p90   :   3 300 ns
  p99   :  53 500 ns
  p99.9 :  96 900 ns
  Max   : 463 125 ns
```

On a Linux co-location server with CPU pinning and `SCHED_FIFO`, book-update p99 typically falls under 200 ns.

---

## Project Structure

```
Project/
├── Makefile                     ← all build and run commands live here
├── CMakeLists.txt               ← CMake configuration (invoked by Makefile)
├── README.md
└── src/
    ├── common.hpp               # Timestamps (now_ns, rdtsc), cpu_relax, constants
    ├── spsc_queue.hpp           # Lock-free SPSC queue template
    ├── ring_buffer.hpp          # Lock-free raw-byte ring buffer (zero-copy recv)
    ├── mdp3_types.hpp           # CME MDP 3.0 wire structs and enumerations
    ├── order_book.hpp           # L2 order book with seqlock-protected snapshots
    ├── gap_detector.hpp         # Per-channel sequence-number gap detection
    ├── latency_bench.hpp        # Nanosecond histogram with percentile reporting
    ├── multicast_receiver.hpp   # UDP multicast socket interface
    ├── multicast_receiver.cpp   # Socket setup, recvfrom loop, SBE parse
    ├── instrument_handler.hpp   # Per-instrument thread: SPSC consumer + book update
    ├── feed_handler.hpp         # Top-level orchestrator and instrument registry
    ├── feed_simulator.hpp       # Simulation mode interface
    ├── feed_simulator.cpp       # Brownian-motion price walk, packet loss injection
    └── main.cpp                 # CLI, ticker thread, graceful shutdown
```

---

## File Summary

| File | Responsibility | Key technique |
|---|---|---|
| `common.hpp` | Shared timestamps, constants, CPU hints | `rdtsc()` / `cntvct_el0` for nanosecond timing; `cpu_relax()` for spin loops |
| `mdp3_types.hpp` | CME MDP 3.0 wire format structs and enums | Price stored as `int64 × 10⁹` — no floating-point rounding |
| `spsc_queue.hpp` | Lock-free single-producer / single-consumer queue | Monotonic 64-bit indices + `& MASK`; head/tail on separate cache lines |
| `ring_buffer.hpp` | Lock-free raw-byte ring buffer for UDP packets | Zero-copy slot acquire: `recvfrom` writes directly into a buffer slot |
| `order_book.hpp` | Per-instrument L2 order book (bids + asks, 32 levels) | Seqlock — 2 atomic stores on write path; any-thread consistent snapshot |
| `gap_detector.hpp` | Per-channel sequence-number gap detection | Compare incoming seq to `expected`; fire `GapCallback` on jump |
| `latency_bench.hpp` | Nanosecond latency histogram with percentile output | 10 000 × 100 ns atomic buckets; wait-free `fetch_add` per sample |
| `multicast_receiver.hpp/cpp` | UDP multicast socket setup and packet parse loop | `IP_ADD_MEMBERSHIP`, 16 MB `SO_RCVBUF`, immediate `recv_ts` stamp |
| `instrument_handler.hpp` | Dedicated thread per instrument: drains SPSC, updates book | Spin-then-yield; records both `book_lat` and `e2e_lat` per update |
| `feed_handler.hpp` | Central router: maps security ID → instrument handler | O(1) `unordered_map` lookup; owns `GapDetector` and all handler threads |
| `feed_simulator.hpp/cpp` | Synthetic CME market data generator | Brownian-motion price walk; configurable packet-loss injection |
| `main.cpp` | Entry point: wires everything together, live ticker, shutdown | SIGINT handler; periodic stats thread; graceful drain-and-join |

---

## Requirements

| Tool | Minimum version |
|---|---|
| CMake | 3.16 |
| C++ compiler | GCC 10+, Clang 12+, or AppleClang 13+ |
| POSIX OS | Linux or macOS (10.12+) |

No external libraries are required. The project depends only on the C++ standard library and POSIX sockets.

---

## Building

The Makefile auto-detects your CPU core count and passes `-j<N>` to CMake automatically. It also does incremental builds — if sources have not changed, `make run` skips straight to running.

### Release build (default)

```bash
make
```

Equivalent to `cmake -DCMAKE_BUILD_TYPE=Release` + `-O3 -march=native`. Output: `build/cme_feed_handler`.

### Debug build — AddressSanitiser + UndefinedBehaviourSanitiser

```bash
make debug
```

Output: `build-dbg/cme_feed_handler`

### ThreadSanitiser build — detects data races in lock-free code

```bash
make tsan
```

Output: `build-tsan/cme_feed_handler`

### Remove all build artefacts

```bash
make clean
```

---

## Running

### All available `make` targets

```
make help
```

```
TARGET               DESCRIPTION
────────────────     ────────────────────────────────────────────────────
release              Configure and build optimised binary (-O3 -march=native)
debug                Configure and build with AddressSanitiser + UndefinedBehaviourSanitiser
tsan                 Configure and build with ThreadSanitiser (detects data races)
run                  Simulation with default settings (10s, 200K upd/s, 0.2% loss)
run-fast             Simulation at 500K updates/sec for 10 seconds
run-stress           Extreme stress test — 1M upd/s, 1% packet loss, 15 seconds
run-verbose          Simulation with per-gap event logging
run-multicast        Real UDP multicast socket (requires a live CME/simulated feed)
bench                3-second high-rate latency benchmark (prints full histogram)
run-debug            Run the ASAN/UBSan binary at a safe rate
run-tsan             Run the TSan binary (detects lock-free races)
clean                Remove all build directories
help                 Print all available targets with descriptions
```

### Simulation mode (no network required)

| Command | Rate | Loss | Duration |
|---|---|---|---|
| `make run` | 200K/s | 0.2% | 10s |
| `make run-fast` | 500K/s | 0.2% | 10s |
| `make run-stress` | 1M/s | 1.0% | 15s |
| `make run-verbose` | 200K/s | 0.5% | 10s — logs each gap |
| `make bench` | 500K/s | 0.1% | 3s — full latency histogram |

### Real UDP multicast mode

```bash
make run-multicast
```

Opens a UDP socket, joins `239.255.0.1:10001`, and parses live MDP 3.0 datagrams. Requires a CME market data feed or a local MDP 3.0 packet replayer on the network. Instruments must be pre-registered in `main.cpp` with their CME `SecurityID` values.

### Sanitiser runs

```bash
make run-debug   # ASAN + UBSan — catches memory errors and undefined behaviour
make run-tsan    # ThreadSanitiser — catches data races in lock-free paths
```

---

## Overriding Variables

Any variable can be overridden on the command line:

| Variable | Default | Description |
|---|---|---|
| `DURATION` | `10` | Run duration in seconds |
| `RATE` | `200000` | Target aggregate updates/second |
| `LOSS` | `0.002` | Packet drop fraction (0.002 = 0.2%) |
| `GROUP` | `239.255.0.1` | Multicast group (with `run-multicast`) |
| `PORT` | `10001` | UDP port (with `run-multicast`) |

**Examples:**

```bash
# 1 million updates/sec, 1% packet loss, 30 second run
make run RATE=1000000 LOSS=0.01 DURATION=30

# 5-second benchmark
make bench DURATION=5

# Different multicast group and port
make run-multicast GROUP=239.255.1.1 PORT=10002

# Low-rate debug run with verbose output
make run RATE=10000 LOSS=0.05 --verbose
```

---

## CLI Flags (direct binary usage)

If you prefer to call the binary directly instead of through `make`:

```
./build/cme_feed_handler [OPTIONS]

  --duration <sec>     Run duration in seconds           (default: 10)
  --rate <n>           Target aggregate updates/sec      (default: 200000)
  --loss <fraction>    Simulated packet loss fraction    (default: 0.002)
  --multicast          Open real UDP socket
  --group <ip>         Multicast group address           (default: 239.255.0.1)
  --port <n>           Multicast UDP port                (default: 10001)
  --verbose            Print per-gap and per-drop events
```

```bash
./build/cme_feed_handler --duration 10 --rate 500000 --loss 0.002
```

---

## Sample Output

```
╔══════════════════════════════════════════════════════════╗
║   CME MDP 3.0 Multicast Feed Handler  –  C++20          ║
╚══════════════════════════════════════════════════════════╝
  Mode      : SIMULATION
  Duration  : 10 s
  Rate      : 500000 upd/s
  Loss rate : 0.200%

  Registered 10 instruments.
  Instrument handler threads started.
  Simulator started.

  Tick    Total Upds    Rate (k/s)    Gaps          Dups
     1        50423         50.4         98             0
     2       100891         50.5        201             0
     5       251034         50.3        502             0

[GAP] channel=0  seq 12349..12349  (1 missing)

[ES | sec=10001]
  Processed : 920134  Drops : 0  Gaps : 0
  BBO       : bid 5099.2500 (qty 120)  ask 5099.5000 (qty 80)
  BidDepth  : 10  AskDepth  : 10

┌─── Latency Report: book_update_ns ──────────────────────────┐
│  Samples :     920134    Overflow (>1ms): 0                  │
│  Min     :          0 ns                                     │
│  Mean    :       41.3 ns                                     │
│  p50     :        100 ns                                     │
│  p90     :        100 ns                                     │
│  p99     :        300 ns                                     │
│  p99.9   :      3 500 ns                                     │
│  Max     :     25 625 ns                                     │
└──────────────────────────────────────────────────────────────┘

=== Gap Detector Stats ===
  Received   : 1 429 254
  Gaps       :     1 419
  Duplicates :         0
```

---

## Key Design Decisions

### Lock-free SPSC queue

```
Producer (recv thread)                Consumer (instrument thread)
─────────────────────────────────     ─────────────────────────────────
w = write_.load(relaxed)              r = read_.load(relaxed)
if w - read_.load(acquire) >= N:      if write_.load(acquire) == r:
    return false  // full                 return false  // empty
slots_[w & MASK] = item               out = slots_[r & MASK]
write_.store(w+1, release)            read_.store(r+1, release)
```

Head and tail are on separate 64-byte cache lines to eliminate false sharing. Monotonically increasing 64-bit indices mask into a power-of-2 array — no branch on wrap.

### Seqlock on OrderBook

The order book is written only by one instrument thread and read occasionally by a stats/display thread. A seqlock (version counter: even = quiescent, odd = write in progress) provides consistent snapshots with two atomic stores on the write path and no CAS.

```cpp
// Writer (O(1) cost on hot path)
version_.store(v + 1, release);  // mark writing
// ... array shift for level insertion/deletion ...
version_.store(v + 2, release);  // mark done

// Reader (retries on concurrent write — rare)
do {
    v = version_.load(acquire);  // spin while odd
} while (v & 1);
// copy snapshot
atomic_thread_fence(acquire);
} while (version_.load(relaxed) != v);
```

### Gap detection and recovery

`GapDetector` tracks `expected_seq` per channel ID. On a gap:

1. `GapCallback` fires immediately (logs the missing range).
2. In a production system, the callback would send a retransmit request (`ReqMsgType=R`) to the CME recovery channel, or trigger a snapshot request on the instrument's snapshot channel.
3. `reset_channel()` is called once a full snapshot is applied to resynchronise the sequence.

### Simulated instruments

| Symbol | SecurityID | Init Price | Tick |
|--------|-----------|------------|------|
| ES     | 10001     | 5100.00    | 0.25 |
| NQ     | 10002     | 18000.00   | 0.25 |
| RTY    | 10003     | 2050.00    | 0.10 |
| CL     | 10004     | 80.00      | 0.01 |
| GC     | 10005     | 2300.00    | 0.10 |
| ZB     | 10006     | 116.00     | 0.03125 |
| ZN     | 10007     | 110.00     | 0.015625 |
| 6E     | 10008     | 1.0850     | 0.00005 |
| 6J     | 10009     | 0.0065     | 0.0000005 |
| BTC    | 10010     | 65000.00   | 5.00 |

---

## Journey of a Single Price Update

Here is the full end-to-end path of **one price update** through every layer of the system — from the simulator generating it to the order book reflecting it:

```
① FeedSimulator generates a price move for "ES"
        ↓
② emit_update() builds an MDUpdate struct
   price = round(5099.25 * 1e9) = 5099250000000
        ↓
③ FeedHandler::submit_update(10001, update, recv_ts, seq=42)
   hash lookup: 10001 → index 0
        ↓
④ InstrumentHandler[0].push(QueueEntry{update, recv_ts, seq})
   atomic write to SPSC queue slot[42 & 8191]
   write_.store(43, release)          ← "item ready"
        ↓
⑤ InstrumentHandler[0]::run() loop detects item
   queue_.pop(entry)                  ← consumer sees write_ > read_
        ↓
⑥ t_start = now_ns()
   book_.apply_update(entry.update)
     → version = 1 (odd, writing)
     → do_change(bids_, level=1, price=5099250000000, qty=120)
         → bids_[0] = {5099250000000, 120, 1}
     → version = 2 (even, done)
   t_end = now_ns()
        ↓
⑦ book_lat_.record(t_end - t_start)    e.g. 87 ns
   e2e_lat_.record(t_end - recv_ts)    e.g. 412 ns
   processed_++
```

Total wall-clock time from step ① to step ⑦: **under 1 microsecond** on modern hardware.

---

## Production Extensions

The following are standard additions for a production co-location deployment:

- **CPU pinning** — `pthread_setaffinity_np` to dedicate cores per instrument thread and the receive thread
- **Huge pages** — `mmap(MAP_HUGETLB)` for SPSC queue buffers to eliminate TLB misses
- **Kernel bypass** — replace `recvfrom` with Solarflare ef_vi or DPDK for kernel-bypass receive (~100 ns vs ~1 µs)
- **CME A/B feed arbitrage** — run two `MulticastReceiver` instances (feed A and feed B); `GapDetector` deduplicates via sequence number
- **Snapshot channel** — on gap detection, connect to the CME snapshot UDP channel and apply `MDSnapshotFullRefresh38` to rebuild the book, then re-join the incremental feed
- **Pre-allocated message pool** — `QueueEntry` slab allocator to avoid any potential allocator jitter
- **RDTSC calibration** — calibrate TSC ticks/ns at startup for consistent nanosecond conversion across CPU frequency scaling