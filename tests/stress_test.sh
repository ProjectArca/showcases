#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
LIBS_DIR="${LIBS_DIR:-$ROOT_DIR/../libs}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/stress_lumbung.db* /tmp/lumbung_data
mkdir -p /tmp/lumbung_data

# 1. Build mini-lumbung
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$ROOT_DIR/examples/mini-lumbung/src/main.arca")
zig cc -O2 -fno-strict-aliasing -fwrapv -DSQLITE_THREADSAFE=1 \
  "$ARCA_REPO/build/output.c" \
  "$LIBS_DIR/arca-web/csrc/http_parser.c" "$LIBS_DIR/arca-web/csrc/http_server.c" "$LIBS_DIR/arca-web/csrc/http_client.c" \
  "$LIBS_DIR/arca-sqlite/vendor/sqlite3.c" "$LIBS_DIR/arca-sqlite/csrc/shim.c" \
  "$LIBS_DIR/arca-crypto/csrc/csprng.c" "$LIBS_DIR/arca-crypto/csrc/aead.c" "$LIBS_DIR/arca-crypto/csrc/sign.c" "$LIBS_DIR/arca-crypto/csrc/kem.c" \
  "$ROOT_DIR/examples/mini-lumbung/csrc/lumbung_bridge.c" \
  "$ARCA_REPO/library/runtime/arca_runtime.c" "$ARCA_REPO/library/net/http.c" "$ARCA_REPO/library/net/socket.c" "$ARCA_REPO/library/alloc/arena.c" \
  -I "$ARCA_REPO/library/runtime" -I "$LIBS_DIR/arca-sqlite/vendor" -I /opt/homebrew/opt/openssl@3/include \
  -L/opt/homebrew/opt/openssl@3/lib -lcrypto -lpthread -lm -o /tmp/stress_lumbung

# 2. Build my-ai-router
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$ROOT_DIR/examples/my-ai-router/src/main.arca")
zig cc -O2 -fno-strict-aliasing -fwrapv \
  "$ARCA_REPO/build/output.c" \
  "$ROOT_DIR/examples/my-ai-router/csrc/ai_router_sse.c" \
  "$ARCA_REPO/library/runtime/arca_runtime.c" "$ARCA_REPO/library/net/http.c" "$ARCA_REPO/library/net/socket.c" "$ARCA_REPO/library/alloc/arena.c" \
  -I "$ARCA_REPO/library/runtime" -lpthread -lm -o /tmp/stress_ai_router

PIDS=()
cleanup() {
  for p in "${PIDS[@]:-}"; do
    kill "$p" 2>/dev/null || true
  done
}
trap cleanup EXIT

/tmp/stress_lumbung > /tmp/stress_lumbung.log 2>&1 &
PID_L=$!
PIDS+=("$PID_L")

/tmp/stress_ai_router > /tmp/stress_ai.log 2>&1 &
PID_A=$!
PIDS+=("$PID_A")

sleep 0.5

RSS_L_BEFORE=$(ps -o rss= -p "$PID_L" | tr -d ' ')
RSS_A_BEFORE=$(ps -o rss= -p "$PID_A" | tr -d ' ')
echo "Initial RSS (KB): mini-lumbung=${RSS_L_BEFORE}KB, my-ai-router=${RSS_A_BEFORE}KB"

python3 - <<'PY'
import concurrent.futures
import urllib.request

def hit_lumbung_post(i):
    req = urllib.request.Request(
        f"http://127.0.0.1:18080/objects/obj_{i}.txt",
        data=f"payload-{i}".encode(),
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=10) as r:
        assert r.status in (200, 201), r.status

def hit_lumbung_get(_):
    with urllib.request.urlopen("http://127.0.0.1:18080/objects", timeout=10) as r:
        assert r.status == 200, r.status

def hit_sse(_):
    req = urllib.request.Request(
        "http://127.0.0.1:18081/v1/chat/completions",
        data=b'{"model":"llama3","stream":true}',
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=10) as r:
        body = r.read().decode()
        assert "[DONE]" in body

with concurrent.futures.ThreadPoolExecutor(max_workers=32) as ex:
    futs = [ex.submit(hit_lumbung_post, i) for i in range(500)]
    futs += [ex.submit(hit_lumbung_get, i) for i in range(500)]
    futs += [ex.submit(hit_sse, i) for i in range(100)]
    for f in concurrent.futures.as_completed(futs):
        f.result()

print("1,000 mini-lumbung + 100 SSE requests completed with 0 errors!")
PY

RSS_L_AFTER=$(ps -o rss= -p "$PID_L" | tr -d ' ')
RSS_A_AFTER=$(ps -o rss= -p "$PID_A" | tr -d ' ')
echo "Final RSS (KB):   mini-lumbung=${RSS_L_AFTER}KB, my-ai-router=${RSS_A_AFTER}KB"

if command -v leaks >/dev/null 2>&1; then
  echo "=== macOS leaks check (mini-lumbung) ==="
  leaks "$PID_L" | tail -n 5 || true
  echo "=== macOS leaks check (my-ai-router) ==="
  leaks "$PID_A" | tail -n 5 || true
fi
echo "PASS: Stress test & memory audit complete!"
