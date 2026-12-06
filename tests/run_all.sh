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

echo "=== 3. Running Crypto SHA-256 KAT vs shasum ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$ROOT_DIR/tests/crypto_kat.arca")
RT_DIR=$(ls -dt "$HOME/.arca/cache/rt-"* | head -n 1)
zig cc -O2 -fno-strict-aliasing -fwrapv \
  "$ARCA_REPO/build/output.c" \
  "$ROOT_DIR/../libs/arca-crypto/c_src/arca_crypto_shim.c" \
  -I "$ARCA_REPO/library/runtime" \
  "$RT_DIR/arca_runtime.o" "$RT_DIR/http.o" "$RT_DIR/socket.o" "$RT_DIR/arena.o" \
  -lpthread -lm -o /tmp/showcases_kat
ACTUAL=$(/tmp/showcases_kat)
EXPECTED=$(printf "hello" | shasum -a 256 | awk '{print $1}')
echo "Actual:   $ACTUAL"
echo "Expected: $EXPECTED"
if [ "$ACTUAL" != "$EXPECTED" ]; then
  echo "FAIL: SHA-256 KAT mismatch!"
  exit 1
fi
echo "PASS: All showcases tests passed!"
