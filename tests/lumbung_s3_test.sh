#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
S3_DIR="$ROOT_DIR/examples/lumbung-s3"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/lbg_e2e_data "$S3_DIR/arca.lock"
mkdir -p /tmp/lbg_e2e_data/dist
echo '<html><body>LumbungS3 SPA</body></html>' > /tmp/lbg_e2e_data/dist/index.html

echo "=== 1. Building LumbungS3 (resolving Git deps into ~/.arca/pkg + arca.lock) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$S3_DIR/src/main.arca")

if [ ! -f "$S3_DIR/arca.lock" ]; then
  echo "FAIL: expected $S3_DIR/arca.lock to be generated!"
  exit 1
fi
echo "Generated arca.lock:"
cat "$S3_DIR/arca.lock"

mv "$ARCA_REPO/build/output" /tmp/lumbung_s3_bin
PORT=19001 \
LUMBUNG_DB_PATH=/tmp/lbg_e2e_data/lumbung.db \
LUMBUNG_STORAGE_DIR=/tmp/lbg_e2e_data/storage \
LUMBUNG_STATIC_DIR=/tmp/lbg_e2e_data/dist \
/tmp/lumbung_s3_bin > /tmp/lumbung_s3.log 2>&1 &
S3_PID=$!
trap 'kill "$S3_PID" 2>/dev/null || true' EXIT
sleep 0.5

BASE="http://127.0.0.1:19001"
curl -sf "$BASE/health" | grep -q '"status":"ok"'
curl -sf "$BASE/" | grep -q 'LumbungS3 SPA'

ADMIN_TOKEN=$(curl -sf -X POST "$BASE/api/auth/login" -H "Content-Type: application/json" \
  -d '{"email":"admin@mail.com","password":"lumbungs3admin"}' | python3 -c "import sys,json; print(json.load(sys.stdin)['token'])")
curl -sf "$BASE/api/auth/verify" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"valid":true'

BUCKET_ID=$(curl -sf -X POST "$BASE/api/buckets" -H "Authorization: Bearer $ADMIN_TOKEN" -H "Content-Type: application/json" \
  -d '{"name":"photos","visibility":"private","versioning":"enabled"}' | python3 -c "import sys,json; print(json.load(sys.stdin)['id'])")

curl -sf -X PUT "$BASE/objects/photos/hello.txt" -H "Authorization: Bearer $ADMIN_TOKEN" -H "Content-Type: text/plain" \
  --data-binary "lumbung-s3-payload-test" | grep -q 'uploaded'

PRESIGN_URL=$(curl -sf -X POST "$BASE/objects/photos/hello.txt/presign" -H "Authorization: Bearer $ADMIN_TOKEN" -H "Content-Type: application/json" \
  -d '{"expires":60}' | python3 -c "import sys,json; print(json.load(sys.stdin)['url'])" | sed "s|http://localhost:9000|$BASE|")
DL_SHA=$(curl -sf "$PRESIGN_URL" | shasum -a 256 | awk '{print $1}')
EXP_SHA=$(printf 'lumbung-s3-payload-test' | shasum -a 256 | awk '{print $1}')
if [ "$DL_SHA" != "$EXP_SHA" ]; then
  echo "FAIL: SHA-256 mismatch! got=$DL_SHA expected=$EXP_SHA"
  exit 1
fi
TAMPERED_URL="${PRESIGN_URL}deadbeef"
test "$(curl -s -o /dev/null -w "%{http_code}" "$TAMPERED_URL")" = "403"
EXPIRED_URL=$(curl -sf -X POST "$BASE/objects/photos/hello.txt/presign" -H "Authorization: Bearer $ADMIN_TOKEN" -H "Content-Type: application/json" \
  -d '{"expires":-10}' | python3 -c "import sys,json; print(json.load(sys.stdin)['url'])" | sed "s|http://localhost:9000|$BASE|")
test "$(curl -s -o /dev/null -w "%{http_code}" "$EXPIRED_URL")" = "403"

UP_ID=$(curl -sf -X POST "$BASE/objects/photos/big.bin?uploads" -H "Authorization: Bearer $ADMIN_TOKEN" | python3 -c "import sys,json; print(json.load(sys.stdin)['uploadId'])")
curl -sf -X PUT "$BASE/objects/photos/big.bin?uploadId=$UP_ID&partNumber=1" -H "Authorization: Bearer $ADMIN_TOKEN" --data-binary "PART1-" | grep -q 'part_uploaded'
curl -sf -X PUT "$BASE/objects/photos/big.bin?uploadId=$UP_ID&partNumber=2" -H "Authorization: Bearer $ADMIN_TOKEN" --data-binary "PART2" | grep -q 'part_uploaded'
curl -sf -X POST "$BASE/objects/photos/big.bin?uploadId=$UP_ID" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q 'completed'
test "$(curl -sf "$BASE/objects/photos/big.bin" -H "Authorization: Bearer $ADMIN_TOKEN")" = "PART1-PART2"

curl -sf -X PUT "$BASE/objects/photos/hello.txt/metadata" -H "Authorization: Bearer $ADMIN_TOKEN" -d '{"author":"arca"}' | grep -q 'updated'
curl -sf "$BASE/objects/photos/hello.txt/metadata" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"author":"arca"'
curl -sf -X PUT "$BASE/objects/photos/hello.txt/tagging" -H "Authorization: Bearer $ADMIN_TOKEN" -d '{"env":"prod"}' | grep -q 'updated'
curl -sf "$BASE/objects/photos/hello.txt/tagging" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"env":"prod"'
curl -sf "$BASE/objects/photos/hello.txt/versions" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"isLatest":true'
curl -sf -X POST "$BASE/api/keys" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q 'LBG'
SHARE_ID=$(curl -sf -X POST "$BASE/api/shares" -H "Authorization: Bearer $ADMIN_TOKEN" -d '{"bucketName":"photos","key":"hello.txt"}' | python3 -c "import sys,json; print(json.load(sys.stdin)['id'])")
curl -sf "$BASE/api/shares/public/$SHARE_ID" | grep -q '"key":"hello.txt"'
curl -sf "$BASE/api/metrics" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"bucketCount":1'

curl -sf -X PUT "$BASE/objects/photos/temp/expire.txt" -H "Authorization: Bearer $ADMIN_TOKEN" --data-binary "tmp-expire" | grep -q 'uploaded'
curl -sf -X POST "$BASE/api/lifecycle/$BUCKET_ID" -H "Authorization: Bearer $ADMIN_TOKEN" -H "Content-Type: application/json" \
  -d '{"name":"expire-tmp","prefix":"temp/","expirationDays":0}' | grep -q 'created'
curl -sf -X POST "$BASE/api/lifecycle/evaluate" -H "Authorization: Bearer $ADMIN_TOKEN" | grep -q '"actions":1'
test "$(curl -s -o /dev/null -w "%{http_code}" "$BASE/objects/photos/temp/expire.txt" -H "Authorization: Bearer $ADMIN_TOKEN")" = "404"

WAL_MODE=$(sqlite3 /tmp/lbg_e2e_data/lumbung.db "PRAGMA journal_mode;")
test "$WAL_MODE" = "wal"
echo "PASS: Full-feature LumbungS3 E2E test verified!"
