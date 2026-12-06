#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
KV_DIR="$ROOT_DIR/examples/arca-kv"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/arca_kv_e2e "$KV_DIR/arca.lock"
mkdir -p /tmp/arca_kv_e2e
SNAP="/tmp/arca_kv_e2e/snapshot.rdb"
PORT=16379

echo "=== 1. Verifying 0 extern fn & building ArcaKV ==="
EXT=$((grep -rn "extern fn" "$KV_DIR/src" --include="*.arca" 2>/dev/null || true) | wc -l | tr -d ' ')
if [ "$EXT" -gt 0 ]; then echo "FAIL: extern fn found in arca-kv ($EXT)"; exit 1; fi
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$KV_DIR/src/main.arca")
mv "$ARCA_REPO/build/output" /tmp/arca_kv_bin

cleanup() {
  if [ -n "${KV_PID:-}" ]; then kill "$KV_PID" 2>/dev/null || true; fi
}
trap cleanup EXIT

/tmp/arca_kv_bin --port "$PORT" --db "$SNAP" > /tmp/arca_kv_1.log 2>&1 &
KV_PID=$!
sleep 0.4

echo "=== 2. Running raw RESP protocol tests (PING, SET+EX, GET, INCR, DEL, MGET, SAVE) ==="
python3 - "$PORT" << 'PY'
import socket, sys, time

port = int(sys.argv[1])

def enc(*args):
    out = f"*{len(args)}\r\n".encode()
    for a in args:
        b = str(a).encode()
        out += f"${len(b)}\r\n".encode() + b + b"\r\n"
    return out

def read_line(f):
    line = f.readline()
    assert line.endswith(b"\r\n"), f"bad line: {line!r}"
    return line[:-2]

def read_resp(f):
    hdr = read_line(f)
    p = chr(hdr[0])
    rest = hdr[1:]
    if p == '+': return rest.decode()
    if p == '-': raise AssertionError(f"RESP error: {rest.decode()}")
    if p == ':': return int(rest)
    if p == '$':
        n = int(rest)
        if n == -1: return None
        data = f.read(n)
        crlf = f.read(2)
        assert crlf == b"\r\n"
        return data.decode()
    if p == '*':
        n = int(rest)
        return [read_resp(f) for _ in range(n)]
    raise AssertionError(f"Unknown RESP prefix: {hdr!r}")

with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
    f = s.makefile("rb")
    s.sendall(enc("PING"))
    assert read_resp(f) == "PONG"

    s.sendall(enc("PING", "arca-resp"))
    assert read_resp(f) == "arca-resp"

    s.sendall(enc("SET", "greeting", "hello\nworld"))
    assert read_resp(f) == "OK"
    s.sendall(enc("GET", "greeting"))
    assert read_resp(f) == "hello\nworld"

    s.sendall(enc("SET", "ephemeral", "soon-gone", "EX", "1"))
    assert read_resp(f) == "OK"
    s.sendall(enc("GET", "ephemeral"))
    assert read_resp(f) == "soon-gone"

    s.sendall(enc("INCR", "counter"))
    assert read_resp(f) == 1
    s.sendall(enc("INCR", "counter"))
    assert read_resp(f) == 2

    s.sendall(enc("SET", "to_delete", "bye"))
    assert read_resp(f) == "OK"
    s.sendall(enc("DEL", "to_delete", "nonexistent"))
    assert read_resp(f) == 1
    s.sendall(enc("GET", "to_delete"))
    assert read_resp(f) is None

    s.sendall(enc("MGET", "greeting", "counter", "missing"))
    assert read_resp(f) == ["hello\nworld", "2", None]

    time.sleep(1.15)
    s.sendall(enc("GET", "ephemeral"))
    assert read_resp(f) is None, "expected EX=1 key to expire"

    s.sendall(enc("SAVE"))
    assert read_resp(f) == "OK"
    s.sendall(enc("QUIT"))
    assert read_resp(f) == "OK"
print("Phase 1 RESP assertions OK")
PY

echo "=== 3. Restarting ArcaKV & verifying disk snapshot persistence ==="
kill "$KV_PID" 2>/dev/null || true
wait "$KV_PID" 2>/dev/null || true
unset KV_PID

/tmp/arca_kv_bin --port "$PORT" --db "$SNAP" > /tmp/arca_kv_2.log 2>&1 &
KV_PID=$!
sleep 0.4

python3 - "$PORT" << 'PY'
import socket, sys
port = int(sys.argv[1])
def enc(*args):
    out = f"*{len(args)}\r\n".encode()
    for a in args:
        b = str(a).encode()
        out += f"${len(b)}\r\n".encode() + b + b"\r\n"
    return out
def read_line(f): return f.readline()[:-2]
def read_resp(f):
    hdr = read_line(f)
    p, rest = chr(hdr[0]), hdr[1:]
    if p == '$':
        n = int(rest)
        if n == -1: return None
        d = f.read(n); f.read(2); return d.decode()
    if p == '*': return [read_resp(f) for _ in range(int(rest))]
    if p == ':': return int(rest)
    return rest.decode()

with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
    f = s.makefile("rb")
    s.sendall(enc("MGET", "greeting", "counter", "ephemeral", "to_delete"))
    assert read_resp(f) == ["hello\nworld", "2", None, None]
    s.sendall(enc("QUIT"))
    assert read_resp(f) == "OK"
print("Phase 2 Persistence assertions OK")
PY

echo "PASS: Full-feature ArcaKV RESP E2E & persistence test verified!"
