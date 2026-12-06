#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
S3_DIR="$ROOT_DIR/examples/lumbung-s3"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/lumbung_s3.db* /tmp/lumbung_s3_data "$S3_DIR/arca.lock"

echo "=== 1. Building LumbungS3 (resolving Git deps into ~/.arca/pkg + arca.lock) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$S3_DIR/src/main.arca")

if [ ! -f "$S3_DIR/arca.lock" ]; then
  echo "FAIL: expected $S3_DIR/arca.lock to be generated!"
  exit 1
fi
echo "Generated arca.lock:"
cat "$S3_DIR/arca.lock"

mv "$ARCA_REPO/build/output" /tmp/lumbung_s3_bin
/tmp/lumbung_s3_bin > /tmp/lumbung_s3.log 2>&1 &
S3_PID=$!
trap 'kill "$S3_PID" 2>/dev/null || true' EXIT
sleep 0.5

echo "=== 2. PUT /my-bucket ==="
curl -sS -X PUT http://127.0.0.1:18082/my-bucket && echo ""

echo "=== 3. GET / (list buckets) ==="
curl -sS http://127.0.0.1:18082/ && echo ""

echo "=== 4. PUT /my-bucket/hello.txt ==="
PUT_RESP=$(curl -sS -X PUT http://127.0.0.1:18082/my-bucket/hello.txt -d 'lumbung-s3-payload-test')
echo "$PUT_RESP"

echo "=== 5. GET /my-bucket/hello.txt & verify SHA-256 ==="
DL_SHA=$(curl -sS http://127.0.0.1:18082/my-bucket/hello.txt | shasum -a 256 | awk '{print $1}')
EXP_SHA=$(printf 'lumbung-s3-payload-test' | shasum -a 256 | awk '{print $1}')
echo "Downloaded SHA-256: $DL_SHA"
echo "Expected SHA-256:   $EXP_SHA"
if [ "$DL_SHA" != "$EXP_SHA" ]; then
  echo "FAIL: SHA-256 mismatch!"
  exit 1
fi

echo "=== 6. DELETE /my-bucket/hello.txt & verify SQLite ==="
curl -sS -X DELETE http://127.0.0.1:18082/my-bucket/hello.txt && echo ""
OBJ_CNT=$(sqlite3 /tmp/lumbung_s3.db "SELECT count(*) FROM objects;")
echo "SQLite objects count after delete: $OBJ_CNT"
if [ "$OBJ_CNT" != "0" ]; then
  echo "FAIL: expected 0 objects after delete"
  exit 1
fi
echo "PASS: LumbungS3 E2E test verified!"
