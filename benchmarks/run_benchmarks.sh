#!/usr/bin/env bash
set -euo pipefail

export PATH="/usr/local/go/bin:$HOME/.bun/bin:$HOME/.cargo/bin:$PATH"
BENCH_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$BENCH_DIR/../.." && pwd)"
ARCA_REPO="$ROOT_DIR/arca"
ARCA_CLI="$ARCA_REPO/target/debug/arca-cli"
OUT_LOG="/tmp/arca_bench_results.txt"
: > "$OUT_LOG"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

echo "=== 0. Environment ===" | tee -a "$OUT_LOG"
echo "OS: $(sw_vers -productName) $(sw_vers -productVersion) ($(sw_vers -buildVersion))" | tee -a "$OUT_LOG"
echo "CPU: $(sysctl -n machdep.cpu.brand_string) ($(sysctl -n hw.ncpu) cores)" | tee -a "$OUT_LOG"
echo "RAM: $(( $(sysctl -n hw.memsize) / 1024 / 1024 / 1024 )) GB" | tee -a "$OUT_LOG"
echo "bun: $(bun --version)" | tee -a "$OUT_LOG"
echo "go: $(go version)" | tee -a "$OUT_LOG"
echo "rustc: $(rustc --version)" | tee -a "$OUT_LOG"
echo "arca: $("$ARCA_CLI" --version | head -n 1)" | tee -a "$OUT_LOG"

cc -O3 -pthread "$BENCH_DIR/tools/http_load.c" -o /tmp/http_load

now_ms() {
  python3 -c 'import time; print(int(time.time()*1000))'
}

echo "" | tee -a "$OUT_LOG"
echo "=== 1. Compiling & Measuring Footprint (http_api/) ===" | tee -a "$OUT_LOG"

echo "  -> building arca (cold + warm)..." | tee -a "$OUT_LOG"
rm -rf ~/.arca/cache
t0=$(now_ms)
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/http_api/arca/src/main.arca" >/dev/null)
t1=$(now_ms)
ARCA_COLD_MS=$((t1 - t0))
mv "$ARCA_REPO/build/output" /tmp/bench_http_arca

t0=$(now_ms)
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/http_api/arca/src/main.arca" >/dev/null)
t1=$(now_ms)
ARCA_WARM_MS=$((t1 - t0))
ARCA_SIZE_KB=$(( $(stat -f%z /tmp/bench_http_arca) / 1024 ))

echo "  -> building go (cold + warm)..." | tee -a "$OUT_LOG"
(cd "$BENCH_DIR/http_api/go" && go clean -cache && go build -ldflags="-s -w" -o /tmp/bench_http_go .)
t0=$(now_ms)
(cd "$BENCH_DIR/http_api/go" && go build -a -ldflags="-s -w" -o /tmp/bench_http_go .)
t1=$(now_ms)
GO_COLD_MS=$((t1 - t0))
t0=$(now_ms)
(cd "$BENCH_DIR/http_api/go" && go build -ldflags="-s -w" -o /tmp/bench_http_go .)
t1=$(now_ms)
GO_WARM_MS=$((t1 - t0))
GO_SIZE_KB=$(( $(stat -f%z /tmp/bench_http_go) / 1024 ))

echo "  -> building rust (axum release)..." | tee -a "$OUT_LOG"
(cd "$BENCH_DIR/http_api/rust" && cargo build --release >/dev/null 2>&1)
t0=$(now_ms)
(cd "$BENCH_DIR/http_api/rust" && touch src/main.rs && cargo build --release >/dev/null 2>&1)
t1=$(now_ms)
RUST_WARM_MS=$((t1 - t0))
cp "$BENCH_DIR/http_api/rust/target/release/bench-http-rust" /tmp/bench_http_rust
RUST_SIZE_KB=$(( $(stat -f%z /tmp/bench_http_rust) / 1024 ))

echo "  -> building bun (--compile)..." | tee -a "$OUT_LOG"
t0=$(now_ms)
bun build --compile "$BENCH_DIR/http_api/bun/server.ts" --outfile /tmp/bench_http_bun >/dev/null 2>&1
t1=$(now_ms)
BUN_COMPILE_MS=$((t1 - t0))
BUN_SIZE_KB=$(( $(stat -f%z /tmp/bench_http_bun) / 1024 ))

echo "FOOTPRINT_COMPILE: arca_cold_ms=$ARCA_COLD_MS arca_warm_ms=$ARCA_WARM_MS arca_kb=$ARCA_SIZE_KB | go_cold_ms=$GO_COLD_MS go_warm_ms=$GO_WARM_MS go_kb=$GO_SIZE_KB | rust_warm_ms=$RUST_WARM_MS rust_kb=$RUST_SIZE_KB | bun_compile_ms=$BUN_COMPILE_MS bun_kb=$BUN_SIZE_KB" | tee -a "$OUT_LOG"

echo "" | tee -a "$OUT_LOG"
echo "=== 2. HTTP API Throughput, Latency & RSS ===" | tee -a "$OUT_LOG"

bench_http() {
  local name="$1"
  local port="$2"
  shift 2
  local t_start=$(now_ms)
  PORT="$port" "$@" >"/tmp/bench_${name}.log" 2>&1 &
  local pid=$!
  while ! curl -sf "http://127.0.0.1:${port}/json" >/dev/null 2>&1; do
    sleep 0.005
  done
  local t_ready=$(now_ms)
  local cold_start_ms=$((t_ready - t_start))
  local idle_rss_kb=$(ps -o rss= -p "$pid" | tr -d ' ')

  /tmp/http_load "$port" 10 500 >/dev/null
  local c10=$(/tmp/http_load "$port" 10 2000)
  local c50=$(/tmp/http_load "$port" 50 3000)
  local peak_rss_kb=$(ps -o rss= -p "$pid" | tr -d ' ')

  kill "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  echo "HTTP_${name}: cold_start_ms=$cold_start_ms idle_rss_kb=$idle_rss_kb peak_rss_kb=$peak_rss_kb c10=$c10 c50=$c50" | tee -a "$OUT_LOG"
}

bench_http arca 18081 /tmp/bench_http_arca
bench_http bun 18082 bun "$BENCH_DIR/http_api/bun/server.ts"
bench_http go 18083 /tmp/bench_http_go
bench_http rust 18084 /tmp/bench_http_rust

echo "" | tee -a "$OUT_LOG"
echo "=== 3. SQLite Heavy I/O (WAL: 50k inserts + 10k reads) ===" | tee -a "$OUT_LOG"

(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/sqlite_io/arca/src/main.arca" >/dev/null)
mv "$ARCA_REPO/build/output" /tmp/bench_sqlite_arca
(cd "$BENCH_DIR/sqlite_io/go" && go mod tidy >/dev/null 2>&1 && go build -ldflags="-s -w" -o /tmp/bench_sqlite_go .)
(cd "$BENCH_DIR/sqlite_io/rust" && cargo build --release >/dev/null 2>&1)
cp "$BENCH_DIR/sqlite_io/rust/target/release/bench-sqlite-rust" /tmp/bench_sqlite_rust

run_sqlite() {
  local name="$1"
  shift
  local res
  res=$(/usr/bin/time -l "$@" 2>/tmp/time_${name}.log)
  local rss_bytes=$(grep "maximum resident set size" "/tmp/time_${name}.log" | awk '{print $1}')
  local rss_mb=$(python3 -c "print(f'{${rss_bytes}/1024/1024:.2f}')")
  echo "SQLITE_${name}: $res peak_rss_mb=$rss_mb" | tee -a "$OUT_LOG"
}

run_sqlite arca /tmp/bench_sqlite_arca
run_sqlite bun bun "$BENCH_DIR/sqlite_io/bun/bench.ts"
run_sqlite go /tmp/bench_sqlite_go
run_sqlite rust /tmp/bench_sqlite_rust

echo "" | tee -a "$OUT_LOG"
echo "=== 4. Compute & Crypto (SHA-256 1MB x 100 + Primes 200k) ===" | tee -a "$OUT_LOG"

(cd "$ARCA_REPO" && "$ARCA_CLI" build "$BENCH_DIR/compute_crypto/arca/src/main.arca" >/dev/null)
mv "$ARCA_REPO/build/output" /tmp/bench_crypto_arca
(cd "$BENCH_DIR/compute_crypto/go" && go build -ldflags="-s -w" -o /tmp/bench_crypto_go .)
(cd "$BENCH_DIR/compute_crypto/rust" && cargo build --release >/dev/null 2>&1)
cp "$BENCH_DIR/compute_crypto/rust/target/release/bench-crypto-rust" /tmp/bench_crypto_rust

echo "CRYPTO_arca: $(/tmp/bench_crypto_arca)" | tee -a "$OUT_LOG"
echo "CRYPTO_bun: $(bun "$BENCH_DIR/compute_crypto/bun/bench.ts")" | tee -a "$OUT_LOG"
echo "CRYPTO_go: $(/tmp/bench_crypto_go)" | tee -a "$OUT_LOG"
echo "CRYPTO_rust: $(/tmp/bench_crypto_rust)" | tee -a "$OUT_LOG"

echo "" | tee -a "$OUT_LOG"
echo "=== BENCHMARKS COMPLETE ===" | tee -a "$OUT_LOG"
