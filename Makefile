# =============================================================================
#  CME MDP 3.0 Multicast Feed Handler — Top-level Makefile
#
#  Wraps CMake configuration and all run modes behind simple make targets.
#
#  Usage:
#     make              → release build (default)
#     make run          → simulation, default settings
#     make run-fast     → simulation, 500K upd/s
#     make run-stress   → simulation, 1M upd/s, high loss
#     make run-verbose  → simulation with per-gap logging
#     make run-multicast → real UDP multicast socket
#     make bench        → quick latency benchmark (3s, high rate)
#     make debug        → debug build (ASAN + UBSan)
#     make tsan         → thread-sanitiser build
#     make run-debug    → run the debug binary
#     make run-tsan     → run the tsan binary
#     make clean        → remove all build artefacts
#     make help         → print this message
# =============================================================================

# ── Directories ───────────────────────────────────────────────────────────────
BUILD_DIR      := build
BUILD_DBG_DIR  := build-dbg
BUILD_TSAN_DIR := build-tsan
BIN            := $(BUILD_DIR)/cme_feed_handler
BIN_DBG        := $(BUILD_DBG_DIR)/cme_feed_handler
BIN_TSAN       := $(BUILD_TSAN_DIR)/cme_feed_handler

# ── Parallelism ───────────────────────────────────────────────────────────────
NPROC := $(shell sysctl -n hw.logicalcpu 2>/dev/null || nproc 2>/dev/null || echo 4)

# ── Simulation defaults (override on command line, e.g. RATE=1000000) ─────────
DURATION := 10
RATE     := 200000
LOSS     := 0.002
GROUP    := 239.255.0.1
PORT     := 10001

# ── Colours ───────────────────────────────────────────────────────────────────
BOLD  := \033[1m
CYAN  := \033[1;36m
GREEN := \033[1;32m
RESET := \033[0m

# =============================================================================
#  Default target
# =============================================================================
.DEFAULT_GOAL := release

.PHONY: release debug tsan \
        run run-fast run-stress run-verbose run-multicast \
        bench \
        run-debug run-tsan \
        clean help

# =============================================================================
#  Build targets
# =============================================================================

## release: Configure and build optimised binary (-O3 -march=native)
release: $(BIN)

$(BIN): CMakeLists.txt $(shell find src -name '*.cpp' -o -name '*.hpp')
	@printf "$(CYAN)$(BOLD)→ Configuring Release build...$(RESET)\n"
	@cmake -S . -B $(BUILD_DIR) \
	       -DCMAKE_BUILD_TYPE=Release \
	       -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
	       --log-level=WARNING
	@printf "$(CYAN)$(BOLD)→ Building with $(NPROC) parallel jobs...$(RESET)\n"
	@cmake --build $(BUILD_DIR) -j$(NPROC)
	@printf "$(GREEN)$(BOLD)✓ Release binary: $(BIN)$(RESET)\n"

## debug: Configure and build with AddressSanitiser + UndefinedBehaviourSanitiser
debug: $(BIN_DBG)

$(BIN_DBG): CMakeLists.txt $(shell find src -name '*.cpp' -o -name '*.hpp')
	@printf "$(CYAN)$(BOLD)→ Configuring Debug build (ASAN + UBSan)...$(RESET)\n"
	@cmake -S . -B $(BUILD_DBG_DIR) \
	       -DCMAKE_BUILD_TYPE=Debug \
	       --log-level=WARNING
	@cmake --build $(BUILD_DBG_DIR) -j$(NPROC)
	@printf "$(GREEN)$(BOLD)✓ Debug binary: $(BIN_DBG)$(RESET)\n"

## tsan: Configure and build with ThreadSanitiser (detects data races)
tsan: $(BIN_TSAN)

$(BIN_TSAN): CMakeLists.txt $(shell find src -name '*.cpp' -o -name '*.hpp')
	@printf "$(CYAN)$(BOLD)→ Configuring TSan build...$(RESET)\n"
	@cmake -S . -B $(BUILD_TSAN_DIR) \
	       -DCMAKE_BUILD_TYPE=Debug \
	       -DTSAN=ON \
	       --log-level=WARNING
	@cmake --build $(BUILD_TSAN_DIR) -j$(NPROC)
	@printf "$(GREEN)$(BOLD)✓ TSan binary: $(BIN_TSAN)$(RESET)\n"

# =============================================================================
#  Run targets  (all require the release binary)
# =============================================================================

## run: Simulation with default settings (10s, 200K upd/s, 0.2% loss)
run: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Running simulation (default settings)...$(RESET)\n"
	$(BIN) --duration $(DURATION) --rate $(RATE) --loss $(LOSS)

## run-fast: Simulation at 500K updates/sec for 10 seconds
run-fast: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Running fast simulation (500K upd/s)...$(RESET)\n"
	$(BIN) --duration 10 --rate 500000 --loss 0.002

## run-stress: Extreme stress test — 1M upd/s, 1% packet loss, 15 seconds
run-stress: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Running stress test (1M upd/s, 1%% loss)...$(RESET)\n"
	$(BIN) --duration 15 --rate 1000000 --loss 0.01

## run-verbose: Simulation with per-gap event logging
run-verbose: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Running verbose simulation...$(RESET)\n"
	$(BIN) --duration 10 --rate 200000 --loss 0.005 --verbose

## run-multicast: Real UDP multicast socket (requires a live CME/simulated feed)
run-multicast: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Opening multicast socket $(GROUP):$(PORT)...$(RESET)\n"
	$(BIN) --multicast --group $(GROUP) --port $(PORT) --duration $(DURATION)

## bench: 3-second high-rate latency benchmark (prints full histogram)
bench: $(BIN)
	@printf "$(CYAN)$(BOLD)→ Running latency benchmark (3s, 500K upd/s)...$(RESET)\n"
	$(BIN) --duration 3 --rate 500000 --loss 0.001

# =============================================================================
#  Sanitiser run targets
# =============================================================================

## run-debug: Run the ASAN/UBSan binary at a safe rate
run-debug: $(BIN_DBG)
	@printf "$(CYAN)$(BOLD)→ Running debug binary (ASAN + UBSan)...$(RESET)\n"
	$(BIN_DBG) --duration 5 --rate 50000 --loss 0.005

## run-tsan: Run the ThreadSanitiser binary (detects lock-free races)
run-tsan: $(BIN_TSAN)
	@printf "$(CYAN)$(BOLD)→ Running TSan binary...$(RESET)\n"
	$(BIN_TSAN) --duration 5 --rate 50000 --loss 0.005

# =============================================================================
#  Housekeeping
# =============================================================================

## clean: Remove all build directories
clean:
	@printf "$(CYAN)$(BOLD)→ Cleaning build directories...$(RESET)\n"
	rm -rf $(BUILD_DIR) $(BUILD_DBG_DIR) $(BUILD_TSAN_DIR)
	@printf "$(GREEN)$(BOLD)✓ Clean$(RESET)\n"

## help: Print all available targets with descriptions
help:
	@printf "\n$(BOLD)CME MDP 3.0 Feed Handler — Makefile targets$(RESET)\n\n"
	@printf "$(CYAN)$(BOLD)  %-20s %s$(RESET)\n" "TARGET" "DESCRIPTION"
	@printf "  %-20s %s\n" "──────────────────" "────────────────────────────────────────────────────"
	@grep -E '^## ' $(MAKEFILE_LIST) \
	  | sed 's/^## //' \
	  | awk -F': ' '{ printf "  $(GREEN)%-20s$(RESET) %s\n", $$1, $$2 }'
	@printf "\n$(BOLD)Override variables:$(RESET)\n"
	@printf "  $(GREEN)%-20s$(RESET) Current: %s\n" "DURATION=<sec>"  "$(DURATION)"
	@printf "  $(GREEN)%-20s$(RESET) Current: %s\n" "RATE=<upd/s>"    "$(RATE)"
	@printf "  $(GREEN)%-20s$(RESET) Current: %s\n" "LOSS=<fraction>" "$(LOSS)"
	@printf "  $(GREEN)%-20s$(RESET) Current: %s\n" "GROUP=<ip>"      "$(GROUP)"
	@printf "  $(GREEN)%-20s$(RESET) Current: %s\n" "PORT=<n>"        "$(PORT)"
	@printf "\n$(BOLD)Examples:$(RESET)\n"
	@printf "  make run RATE=1000000 LOSS=0.01\n"
	@printf "  make run-multicast GROUP=239.255.1.1 PORT=10002\n"
	@printf "  make bench DURATION=5\n\n"
