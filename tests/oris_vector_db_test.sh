#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
O_DIR="$ROOT_DIR/examples/oris-vector-db"
DB_PATH="/tmp/oris_e2e.sqlite"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -f "$DB_PATH" "${DB_PATH}-wal" "${DB_PATH}-shm" /tmp/oris_e2e_bin
echo "=== 1. Building OrisVectorDB (arca-native SIMD + arca-web + arca-sqlite, 0 extern fn) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$O_DIR/src/main.arca")
mv "$ARCA_REPO/build/output" /tmp/oris_e2e_bin

PORT=13008 ORIS_DB_PATH="$DB_PATH" ORIS_DIMS=4 /tmp/oris_e2e_bin > /tmp/oris_e2e.log 2>&1 &
OPID=$!
cleanup() { kill "$OPID" 2>/dev/null || true; rm -f /tmp/oris_e2e_bin; }
trap cleanup EXIT
for i in $(seq 1 80); do curl -sf "http://127.0.0.1:13008/health" >/dev/null && break; sleep 0.05; done

BASE="http://127.0.0.1:13008"
curl -sf "$BASE/health" | grep -q '"simd":"neon"'
curl -sf -X POST "$BASE/upsert" -d '{"id":"doc-rust","text":"systems memory safety","vec":"0.1,0.9,0.0,0.0"}' | grep -q '"ok":true'
curl -sf -X POST "$BASE/upsert" -d '{"id":"doc-arca","text":"arca native neon web","vec":"0.95,0.05,0.0,0.0"}' | grep -q '"ok":true'
curl -sf "$BASE/stats" | grep -q '"count":2'

SEARCH_RES=$(curl -sf -X POST "$BASE/search" -d '{"vec":"1.0,0.0,0.0,0.0"}')
echo "Search 1: $SEARCH_RES"
echo "$SEARCH_RES" | grep -q '"best_id":"doc-arca"'
echo "$SEARCH_RES" | grep -q '"scanned":2'

# Restart and verify SQLite WAL persistence
kill "$OPID"
wait "$OPID" 2>/dev/null || true
PORT=13008 ORIS_DB_PATH="$DB_PATH" ORIS_DIMS=4 /tmp/oris_e2e_bin > /tmp/oris_e2e_2.log 2>&1 &
OPID=$!
for i in $(seq 1 80); do curl -sf "http://127.0.0.1:13008/health" >/dev/null && break; sleep 0.05; done

curl -sf "$BASE/stats" | grep -q '"count":2'
SEARCH_RES2=$(curl -sf -X POST "$BASE/search" -d '{"vec":"0.0,1.0,0.0,0.0"}')
echo "Search 2 (post-restart): $SEARCH_RES2"
echo "$SEARCH_RES2" | grep -q '"best_id":"doc-rust"'
echo "PASS: Full-feature OrisVectorDB (SIMD cosine + FrameArena + persistence) E2E verified!"
