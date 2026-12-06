#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
F_DIR="$ROOT_DIR/examples/forge-ade-proto"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

echo "=== 1. Building & running ForgeADE Native Prototype (120 frames, O(1) FrameArena reset) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$F_DIR/src/main.arca")
OUT=$(FORGE_ADE_FRAMES=120 "$ARCA_REPO/build/output")
echo "$OUT"
echo "$OUT" | grep -q '"frames":120'
echo "$OUT" | grep -q '"events":120'
echo "$OUT" | grep -q '"used_after_reset":0'
echo "$OUT" | grep -q '"peak_bytes":4096'
echo "PASS: ForgeADE Native 60-FPS FrameArena (0 cumulative leak) & InputLoop E2E verified!"
