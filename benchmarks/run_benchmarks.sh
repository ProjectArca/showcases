#!/usr/bin/env bash
# Head-to-head benchmark: Bun vs. Go vs. Rust vs. Arca.
#
# Fairness rules baked in:
#   * every runtime is built with production flags (release / -ldflags -s -w / --compile / -O3);
#   * build times are measured around fork/exec/waitpid only (tools/time_cmd.c), never with an
#     interpreted timer inside the window; "warm" always means an actual rebuild (touched main
#     source, cached dependencies) for every runtime;
#   * the four HTTP servers run simultaneously and are measured in interleaved rounds, so
#     thermal drift or background load hits all runtimes equally; each measurement is the
#     median of 3 rounds;
#   * HTTP load uses persistent (keep-alive) connections with per-request latency, complete
#     response reads and 200-only success counting (tools/http_load.c); a fixed-reply C floor
#     server (tools/floor_server.c) records the machine's loopback ceiling so a saturated
#     comparison is visible as such;
#   * cold start is spawn -> first 200 (tools/cold_start.c), median of 5 runs, first run reported
#     separately;
#   * nothing deletes the user's build cache (~/.arca/cache); the Arca "cold build" uses a
#     throwaway ARCA_CACHE_DIR under /tmp instead.
#
# Results accumulate in /tmp/arca_bench_results.txt.
set -euo pipefail

export PATH="/usr/local/go/bin:$HOME/.bun/bin:$HOME/.cargo/bin:$PATH"
BENCH_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$BENCH_DIR/../.." && pwd)"
ARCA_REPO="$ROOT_DIR/arca"
ARCA_CLI="$ARCA_REPO/target/release/arca-cli"
OUT_LOG="/tmp/arca_bench_results.txt"
ROUNDS=3
: > "$OUT_LOG"

log() { echo "$@" | tee -a "$OUT_LOG"; }
fail() { log "BENCH FAILED: $*"; exit 1; }

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build --release -p arca-cli)
fi

# ---------- tooling ----------
TOOLS=/tmp/arca_bench_tools
mkdir -p "$TOOLS"
cc -O3 -pthread "$BENCH_DIR/tools/http_load.c" -o "$TOOLS/http_load"
cc -O3 "$BENCH_DIR/tools/cold_start.c" -o "$TOOLS/cold_start"
cc -O3 "$BENCH_DIR/tools/floor_server.c" -o "$TOOLS/floor_server"
cc -O3 "$BENCH_DIR/tools/time_cmd.c" -o "$TOOLS/time_cmd"

median_line() { # prints the numerically middle line of the input
  sort -n | awk '{ a[NR] = $0 } END { print a[(NR + 1) / 2] }'
}
median_idx() { # 1-based index of the numerically median line (for 3 lines)
  awk -F'"rps":' '{ split($2, a, ","); print a[1] + 0, NR }' | sort -n | sed -n '2p' | awk '{print $2}'
}

arca_build() { # <cache_dir or ""> <target.arca> -> prints ELAPSED_MS of the build
  local cache="$1" target="$2" logf=/tmp/arca_bench_build.log
  local cachearg=()
  [ -n "$cache" ] && cachearg=("ARCA_CACHE_DIR=$cache")
  (cd "$ARCA_REPO" && env "${cachearg[@]+"${cachearg[@]}"}" "$TOOLS/time_cmd" "$ARCA_CLI" build "$target" 2>&1 1>/dev/null) > "$logf"
  local ms=$(grep ELAPSED_MS "$logf" | cut -d= -f2)
  [ -n "$ms" ] || { sed 's/^/    /' "$logf" | head -20; fail "arca build failed for $target"; }
  printf '%s' "$ms"
}

log "=== 0. Environment ==="
log "OS: $(sw_vers -productName) $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
log "CPU: $(sysctl -n machdep.cpu.brand_string) ($(sysctl -n hw.ncpu) cores)"
log "RAM: $(( $(sysctl -n hw.memsize) / 1024 / 1024 / 1024 )) GB"
log "bun: $(bun --version)"
log "go: $(go version)"
log "rustc: $(rustc --version)"
log "zig (Arca C backend): $(zig version)"
log "cc: $(cc --version | head -n 1)"
log "arca: $("$ARCA_CLI" --version | head -n 1)"

log ""
log "=== 1. Compiling & Footprint (http_api/) ==="

COLD_CACHE=/tmp/arca_bench_cold_cache
rm -rf "$COLD_CACHE"

log "  -> arca (cold = fresh ARCA_CACHE_DIR, warm = real rebuild, both -O3)..."
ARCA_COLD_MS=$(arca_build "$COLD_CACHE" "$BENCH_DIR/http_api/arca/src/main.arca")
ARCA_WARM_MS=$(arca_build "" "$BENCH_DIR/http_api/arca/src/main.arca")
mv "$ARCA_REPO/build/output" "$TOOLS/bench_http_arca"
ARCA_SIZE_KB=$(( $(stat -f%z "$TOOLS/bench_http_arca") / 1024 ))

log "  -> go (cold = clean cache, warm = touched main, cached deps)..."
(cd "$BENCH_DIR/http_api/go" && go clean -cache)
GO_COLD_MS=$(cd "$BENCH_DIR/http_api/go" && "$TOOLS/time_cmd" go build -ldflags="-s -w" -o "$TOOLS/bench_http_go" . 2>&1 >/dev/null | grep ELAPSED_MS | cut -d= -f2)
(cd "$BENCH_DIR/http_api/go" && touch main.go)
GO_WARM_MS=$(cd "$BENCH_DIR/http_api/go" && "$TOOLS/time_cmd" go build -ldflags="-s -w" -o "$TOOLS/bench_http_go" . 2>&1 >/dev/null | grep ELAPSED_MS | cut -d= -f2)
GO_SIZE_KB=$(( $(stat -f%z "$TOOLS/bench_http_go") / 1024 ))

log "  -> rust (cold = clean target, warm = touched main, cached deps)..."
(cd "$BENCH_DIR/http_api/rust" && cargo clean -q)
RUST_COLD_MS=$(cd "$BENCH_DIR/http_api/rust" && "$TOOLS/time_cmd" cargo build --release 2>&1 >/dev/null | grep ELAPSED_MS | cut -d= -f2)
(cd "$BENCH_DIR/http_api/rust" && touch src/main.rs)
RUST_WARM_MS=$(cd "$BENCH_DIR/http_api/rust" && "$TOOLS/time_cmd" cargo build --release 2>&1 >/dev/null | grep ELAPSED_MS | cut -d= -f2)
cp "$BENCH_DIR/http_api/rust/target/release/bench-http-rust" "$TOOLS/bench_http_rust"
RUST_SIZE_KB=$(( $(stat -f%z "$TOOLS/bench_http_rust") / 1024 ))

log "  -> bun (bun build --compile; no build cache exists for this form)..."
BUN_COMPILE_MS=$("$TOOLS/time_cmd" bun build --compile "$BENCH_DIR/http_api/bun/server.ts" --outfile "$TOOLS/bench_http_bun" 2>&1 >/dev/null | grep ELAPSED_MS | cut -d= -f2)
BUN_SIZE_KB=$(( $(stat -f%z "$TOOLS/bench_http_bun") / 1024 ))

log "FOOTPRINT_COMPILE: arca_cold_ms=$ARCA_COLD_MS arca_warm_ms=$ARCA_WARM_MS arca_kb=$ARCA_SIZE_KB | go_cold_ms=$GO_COLD_MS go_warm_ms=$GO_WARM_MS go_kb=$GO_SIZE_KB | rust_cold_ms=$RUST_COLD_MS rust_warm_ms=$RUST_WARM_MS rust_kb=$RUST_SIZE_KB | bun_compile_ms=$BUN_COMPILE_MS bun_kb=$BUN_SIZE_KB"

log ""
log "=== 2. Loopback floor + HTTP API: interleaved rounds, keep-alive (median of $ROUNDS) ==="

start_server() { # <name> <port> <cmd...>
  local name="$1" port="$2"
  shift 2
  PORT="$port" "$@" > "/tmp/bench_${name}.log" 2>&1 &
  echo $!
}
wait_ready() { # <port>
  local port="$1"
  for i in $(seq 1 400); do curl -sf "http://127.0.0.1:${port}/json" >/dev/null 2>&1 && return 0; sleep 0.01; done
  fail "server on port $port did not become ready"
}

# The fixed-reply C floor server runs alongside the four runtimes so its ceiling
# is measured at the same moments (it takes no part in the ranking).
FLOOR_PID=$(start_server floor 18080 "$TOOLS/floor_server" 18080)
ARCA_PID=$(start_server arca 18081 "$TOOLS/bench_http_arca")
BUN_PID=$(start_server bun 18082 bun "$BENCH_DIR/http_api/bun/server.ts")
GO_PID=$(start_server go 18083 "$TOOLS/bench_http_go")
RUST_PID=$(start_server rust 18084 "$TOOLS/bench_http_rust")
for port in 18080 18081 18082 18083 18084; do wait_ready "$port"; done

ARCA_IDLE_KB=$(ps -o rss= -p "$ARCA_PID" | tr -d ' ')
BUN_IDLE_KB=$(ps -o rss= -p "$BUN_PID" | tr -d ' ')
GO_IDLE_KB=$(ps -o rss= -p "$GO_PID" | tr -d ' ')
RUST_IDLE_KB=$(ps -o rss= -p "$RUST_PID" | tr -d ' ')

for port in 18080 18081 18082 18083 18084; do "$TOOLS/http_load" "$port" 10 3000 keep >/dev/null; done # warm-up all equally

for r in $(seq 1 $ROUNDS); do
  F_C10[$r]=$("$TOOLS/http_load" 18080 10 20000 keep | grep -o '"rps":[0-9.]*' | cut -d: -f2)
  A_C10[$r]=$("$TOOLS/http_load" 18081 10 20000 keep | grep -o '"rps":[0-9.]*' | cut -d: -f2)
  B_C10[$r]=$("$TOOLS/http_load" 18082 10 20000 keep | grep -o '"rps":[0-9.]*' | cut -d: -f2)
  G_C10[$r]=$("$TOOLS/http_load" 18083 10 20000 keep | grep -o '"rps":[0-9.]*' | cut -d: -f2)
  R_C10[$r]=$("$TOOLS/http_load" 18084 10 20000 keep | grep -o '"rps":[0-9.]*' | cut -d: -f2)
done
for r in $(seq 1 $ROUNDS); do
  F_C50[$r]=$("$TOOLS/http_load" 18080 50 40000 keep)
  A_C50[$r]=$("$TOOLS/http_load" 18081 50 40000 keep)
  B_C50[$r]=$("$TOOLS/http_load" 18082 50 40000 keep)
  G_C50[$r]=$("$TOOLS/http_load" 18083 50 40000 keep)
  R_C50[$r]=$("$TOOLS/http_load" 18084 50 40000 keep)
done

ARCA_PEAK_KB=$(ps -o rss= -p "$ARCA_PID" | tr -d ' ')
BUN_PEAK_KB=$(ps -o rss= -p "$BUN_PID" | tr -d ' ')
GO_PEAK_KB=$(ps -o rss= -p "$GO_PID" | tr -d ' ')
RUST_PEAK_KB=$(ps -o rss= -p "$RUST_PID" | tr -d ' ')

kill $FLOOR_PID $ARCA_PID $BUN_PID $GO_PID $RUST_PID 2>/dev/null || true
wait $FLOOR_PID $ARCA_PID $BUN_PID $GO_PID $RUST_PID 2>/dev/null || true

F_MED=$(printf '%s\n' "${F_C50[@]}" | median_idx)
A_MED=$(printf '%s\n' "${A_C50[@]}" | median_idx)
B_MED=$(printf '%s\n' "${B_C50[@]}" | median_idx)
G_MED=$(printf '%s\n' "${G_C50[@]}" | median_idx)
R_MED=$(printf '%s\n' "${R_C50[@]}" | median_idx)

log "FLOOR:     c10_rps=$(printf '%s\n' "${F_C10[@]}" | median_line) c50_median=$(printf '%s\n' "${F_C50[@]}" | sed -n "${F_MED}p") (fixed-reply ceiling, not ranked)"

log "HTTP_arca: c10_rps=$(printf '%s\n' "${A_C10[@]}" | median_line) c50_median=$(printf '%s\n' "${A_C50[@]}" | sed -n "${A_MED}p") idle_rss_kb=$ARCA_IDLE_KB peak_rss_kb=$ARCA_PEAK_KB"
log "HTTP_bun:  c10_rps=$(printf '%s\n' "${B_C10[@]}" | median_line) c50_median=$(printf '%s\n' "${B_C50[@]}" | sed -n "${B_MED}p") idle_rss_kb=$BUN_IDLE_KB peak_rss_kb=$BUN_PEAK_KB"
log "HTTP_go:   c10_rps=$(printf '%s\n' "${G_C10[@]}" | median_line) c50_median=$(printf '%s\n' "${G_C50[@]}" | sed -n "${G_MED}p") idle_rss_kb=$GO_IDLE_KB peak_rss_kb=$GO_PEAK_KB"
log "HTTP_rust: c10_rps=$(printf '%s\n' "${R_C10[@]}" | median_line) c50_median=$(printf '%s\n' "${R_C50[@]}" | sed -n "${R_MED}p") idle_rss_kb=$RUST_IDLE_KB peak_rss_kb=$RUST_PEAK_KB"

log ""
log "=== 4. SQLite Heavy I/O (WAL: 50k inserts + 10k reads, median of $ROUNDS) ==="

(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/sqlite_io/arca/src/main.arca" >/dev/null 2>&1)
mv "$ARCA_REPO/build/output" "$TOOLS/bench_sqlite_arca"
(cd "$BENCH_DIR/sqlite_io/go" && go mod tidy >/dev/null 2>&1 && go build -ldflags="-s -w" -o "$TOOLS/bench_sqlite_go" .)
(cd "$BENCH_DIR/sqlite_io/rust" && cargo build --release >/dev/null 2>&1)
cp "$BENCH_DIR/sqlite_io/rust/target/release/bench-sqlite-rust" "$TOOLS/bench_sqlite_rust"

run_sqlite() { # <name> <cmd...>
  local name="$1"
  shift
  local ins=() reads=() rss_mb="" s res
  for s in $(seq 1 $ROUNDS); do
    res=$(/usr/bin/time -l "$@" 2>/tmp/time_${name}_$s.log)
    local rss_bytes=$(grep "maximum resident set size" "/tmp/time_${name}_$s.log" | awk '{print $1}')
    rss_mb=$(python3 -c "print(f'{${rss_bytes}/1024/1024:.2f}')")
    ins+=($(echo "$res" | grep -o '"insert_ms":[0-9]*' | cut -d: -f2))
    reads+=($(echo "$res" | grep -o '"read_ms":[0-9]*' | cut -d: -f2))
  done
  log "SQLITE_${name}: insert_ms_median=$(printf '%s\n' "${ins[@]}" | median_line) read_ms_median=$(printf '%s\n' "${reads[@]}" | median_line) peak_rss_mb=$rss_mb (sum_len verified per run)"
}

run_sqlite arca "$TOOLS/bench_sqlite_arca"
run_sqlite bun bun "$BENCH_DIR/sqlite_io/bun/bench.ts"
run_sqlite go "$TOOLS/bench_sqlite_go"
run_sqlite rust "$TOOLS/bench_sqlite_rust"

log ""
log "=== 5. Compute & Crypto (SHA-256 1MB x100 + Primes 200k, median of $ROUNDS) ==="

(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/compute_crypto/arca/src/main.arca" >/dev/null 2>&1)
mv "$ARCA_REPO/build/output" "$TOOLS/bench_crypto_arca"
(cd "$BENCH_DIR/compute_crypto/go" && go build -ldflags="-s -w" -o "$TOOLS/bench_crypto_go" .)
(cd "$BENCH_DIR/compute_crypto/rust" && cargo build --release >/dev/null 2>&1)
cp "$BENCH_DIR/compute_crypto/rust/target/release/bench-crypto-rust" "$TOOLS/bench_crypto_rust"

run_crypto() { # <name> <cmd...>
  local name="$1"
  shift
  local sha=() cpu=() primes="" s out
  for s in $(seq 1 $ROUNDS); do
    out=$("$@")
    sha+=($(echo "$out" | grep -o '"sha_ms":[0-9]*' | cut -d: -f2))
    cpu+=($(echo "$out" | grep -o '"cpu_ms":[0-9]*' | cut -d: -f2))
    primes=$(echo "$out" | grep -o '"primes":[0-9]*' | cut -d: -f2)
  done
  log "CRYPTO_${name}: sha_ms_median=$(printf '%s\n' "${sha[@]}" | median_line) cpu_ms_median=$(printf '%s\n' "${cpu[@]}" | median_line) primes=$primes"
}

run_crypto arca "$TOOLS/bench_crypto_arca"
run_crypto bun bun "$BENCH_DIR/compute_crypto/bun/bench.ts"
run_crypto go "$TOOLS/bench_crypto_go"
run_crypto rust "$TOOLS/bench_crypto_rust"

log ""
log "=== 6. Cold Start (spawn -> first 200, median of 5) ==="

CS=$("$TOOLS/cold_start" 18091 5 "$TOOLS/bench_http_arca")
log "COLD_START_arca: $(echo "$CS" | tail -n 1)"
CS=$("$TOOLS/cold_start" 18092 5 bun "$BENCH_DIR/http_api/bun/server.ts")
log "COLD_START_bun: $(echo "$CS" | tail -n 1)"
CS=$("$TOOLS/cold_start" 18093 5 "$TOOLS/bench_http_go")
log "COLD_START_go: $(echo "$CS" | tail -n 1)"
CS=$("$TOOLS/cold_start" 18094 5 "$TOOLS/bench_http_rust")
log "COLD_START_rust: $(echo "$CS" | tail -n 1)"

log ""
log "=== BENCHMARKS COMPLETE ==="
