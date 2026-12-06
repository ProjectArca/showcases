#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
K_DIR="$ROOT_DIR/examples/kilat-js"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -f "$K_DIR/arca.lock"
echo "=== 1. Building KilatJS (Arca) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$K_DIR/src/main.arca")

mv "$ARCA_REPO/build/output" /tmp/kilat_e2e_bin
PORT=13005 /tmp/kilat_e2e_bin > /tmp/kilat_e2e.log 2>&1 &
KPID=$!
trap 'kill "$KPID" 2>/dev/null || true' EXIT
sleep 0.5

BASE="http://127.0.0.1:13005"
curl -sf "$BASE/" | grep -q 'Welcome to KilatJS Core API!'
curl -sf "$BASE/about" | grep -q 'KilatJS on Arca Native'
curl -sf "$BASE/openapi.json" | grep -q '"openapi":"3.0.0"'
curl -sf "$BASE/docs" | grep -q 'KilatJS Arca OpenAPI 3.0'
curl -sf "$BASE/api/hello?name=Arca" | grep -q 'Hello, Arca!'
curl -sf "$BASE/api/health" | grep -q '"runtime":"arca-kqueue"'
curl -sf "$BASE/api/users/42" | grep -q '"id":"42"'
curl -sf "$BASE/api/posts/7" | grep -q '"id":"7"'
curl -sf -X POST "$BASE/api/echo" -d '{"text":"hi"}' | grep -q '"text":"hi"'

test "$(curl -s -o /dev/null -w "%{http_code}" "$BASE/api/profile")" = "401"
JWT=$(python3 - << 'PY'
import hmac, hashlib, base64, json
def b64u(b): return base64.urlsafe_b64encode(b).rstrip(b'=').decode()
h = b64u(json.dumps({"alg":"HS256","typ":"JWT"}, separators=(',',':')).encode())
p = b64u(json.dumps({"id":1,"name":"ArcaUser"}, separators=(',',':')).encode())
sig = b64u(hmac.new(b"my-super-secret", f"{h}.{p}".encode(), hashlib.sha256).digest())
print(f"{h}.{p}.{sig}")
PY
)
curl -sf "$BASE/api/profile" -H "Authorization: Bearer $JWT" | grep -q 'ArcaUser'
echo "PASS: Full-feature KilatJS E2E test verified!"
