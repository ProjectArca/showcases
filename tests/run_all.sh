#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"

if [ ! -x "$ARCA_CLI" ]; then
  echo "Building arca-cli..."
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

echo "=== 1. Checking all Arca files in showcases/ ==="
for f in "$ROOT_DIR"/examples/*/src/main.arca "$ROOT_DIR"/tests/*.arca "$ROOT_DIR"/playground/*.arca; do
  "$ARCA_CLI" check "$f"
done

echo "=== 2. Running tests/lang_features.arca ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" run "$ROOT_DIR/tests/lang_features.arca")

echo "=== 3. Running Crypto SHA-256 KAT & OpenSSL 3.5.2 PQC (ML-DSA-65, ML-KEM-768, Hybrid) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build --emit-c "$ROOT_DIR/tests/crypto_kat.arca")
zig cc -O2 -fno-strict-aliasing -fwrapv \
  "$ARCA_REPO/build/output.c" \
  "$ROOT_DIR/../libs/arca-crypto/csrc/csprng.c" \
  "$ROOT_DIR/../libs/arca-crypto/csrc/aead.c" \
  "$ROOT_DIR/../libs/arca-crypto/csrc/sign.c" \
  "$ROOT_DIR/../libs/arca-crypto/csrc/kem.c" \
  "$ARCA_REPO/library/runtime/arca_runtime.c" \
  "$ARCA_REPO/library/runtime/arca_collections.c" \
  "$ARCA_REPO/library/runtime/arca_rt_extra.c" \
  "$ARCA_REPO/library/net/http.c" \
  "$ARCA_REPO/library/net/http_client.c" \
  "$ARCA_REPO/library/net/socket.c" \
  "$ARCA_REPO/library/alloc/arena.c" \
  -I "$ARCA_REPO/library/runtime" \
  -I /opt/homebrew/opt/openssl@3/include \
  -L/opt/homebrew/opt/openssl@3/lib -lcrypto -lpthread -lm \
  -o /tmp/showcases_kat
OUT=$(/tmp/showcases_kat)
echo "$OUT"
ACTUAL_SHA=$(echo "$OUT" | sed -n '1p')
EXPECTED_SHA=$(printf "hello" | shasum -a 256 | awk '{print $1}')
if [ "$ACTUAL_SHA" != "$EXPECTED_SHA" ]; then
  echo "FAIL: SHA-256 KAT mismatch! got=$ACTUAL_SHA expected=$EXPECTED_SHA"
  exit 1
fi
for line_num in 2 3 4 5; do
  val=$(echo "$OUT" | sed -n "${line_num}p")
  if [ "$val" != "1" ]; then
    echo "FAIL: PQC/Sign test line $line_num returned '$val' (expected 1)"
    exit 1
  fi
done
echo "PASS: All showcases tests (incl. ML-DSA-65 & ML-KEM-768) passed!"
run_with_timeout() {
  local secs="$1"
  shift
  python3 - "$secs" "$@" <<'PY'
import os, signal, subprocess, sys
timeout = int(sys.argv[1])
cmd = sys.argv[2:]
p = subprocess.Popen(cmd, start_new_session=True)
try:
    sys.exit(p.wait(timeout=timeout))
except subprocess.TimeoutExpired:
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    sys.stderr.write(f"TIMEOUT: {' '.join(cmd)} exceeded {timeout}s\n")
    sys.exit(124)
PY
}
export ARCA_RUN_TIMEOUT_SECS="${ARCA_RUN_TIMEOUT_SECS:-30}"

echo "=== 4. Running arca-notes IPC round-trip test ==="
run_with_timeout 45 "$ROOT_DIR/tests/notes_ipc_test.sh"
echo "=== 5. Running LumbungS3 E2E test ==="
run_with_timeout 60 "$ROOT_DIR/tests/lumbung_s3_test.sh"
echo "=== 6. Running MyAiRouter E2E test ==="
run_with_timeout 60 "$ROOT_DIR/tests/my_ai_router_test.sh"
echo "=== 7. Running KilatJS E2E test ==="
run_with_timeout 60 "$ROOT_DIR/tests/kilat_js_test.sh"
echo "=== 8. Running ArcaKV RESP E2E test ==="
run_with_timeout 60 "$ROOT_DIR/tests/run_kv_e2e.sh"
echo "=== 9. Running OrisVectorDB SIMD & persistence E2E test ==="
run_with_timeout 60 "$ROOT_DIR/tests/oris_vector_db_test.sh"
echo "=== 10. Running ForgeADE Native FrameArena & Canvas E2E test ==="
run_with_timeout 45 "$ROOT_DIR/tests/forge_ade_test.sh"

echo "=== 11. Running ArcaEdge Industrial IoT Gateway E2E test ==="
run_with_timeout 45 "$ROOT_DIR/tests/run_edge_e2e.sh"
