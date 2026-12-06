#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"

for f in "$ROOT_DIR"/playground/*.arca; do
  echo ">>> Running $(basename "$f")"
  (cd "$ARCA_REPO" && "$ARCA_CLI" run "$f")
done
