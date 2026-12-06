#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
EDGE_DIR="$ROOT_DIR/examples/arca-edge"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/arca_edge_e2e "$EDGE_DIR/arca.lock"
mkdir -p /tmp/arca_edge_e2e

echo "=== 1. Verifying 0 extern fn & <= 400 line modularity in arca-edge ==="
EXT=$((grep -rn "extern fn" "$EDGE_DIR/src" --include="*.arca" 2>/dev/null || true) | wc -l | tr -d ' ')
if [ "$EXT" -gt 0 ]; then
  echo "FAIL: extern fn found in arca-edge ($EXT)"
  exit 1
fi
while IFS= read -r -d '' f; do
  lines=$(wc -l < "$f")
  if [ "$lines" -gt 400 ]; then
    echo "FAIL: $f exceeds 400 lines ($lines)"
    exit 1
  fi
done < <(find "$EDGE_DIR/src" -name '*.arca' -print0)

echo "=== 2. Building arca-edge IoT Gateway ==="
ARCA_BUILD_DIR=/tmp/arca_edge_e2e/build "$ARCA_CLI" build "$EDGE_DIR/src/main.arca"
EDGE_BIN=/tmp/arca_edge_e2e/build/output

SLAVE_PID=""
BROKER_PID=""
EDGE_PID=""
EDGE_JSON_PID=""
cleanup() {
  for p in "${EDGE_PID:-}" "${EDGE_JSON_PID:-}" "${BROKER_PID:-}" "${SLAVE_PID:-}"; do
    if [ -n "$p" ]; then kill "$p" 2>/dev/null || true; fi
  done
}
trap cleanup EXIT

MB_PORT=19502
MQ_PORT=19883
HTTP_PORT=19085
DB_PATH="/tmp/arca_edge_e2e/edge.db"
COIL_LOG="/tmp/arca_edge_e2e/coil_writes.log"
SLAVE_READY="/tmp/arca_edge_e2e/slave.ready"
BROKER_READY="/tmp/arca_edge_e2e/broker.ready"

cat > /tmp/arca_edge_e2e/modbus_slave.py << 'PY'
import socket, struct, sys, threading

HOLDING = {0: 264, 1: 1013}
COILS = {0: 0}
LOG_PATH = sys.argv[3]

def handle(conn):
    try:
        while True:
            hdr = conn.recv(7)
            if len(hdr) < 7:
                break
            tx, proto, length, unit = struct.unpack('>HHHB', hdr)
            pdu = conn.recv(length - 1)
            if not pdu:
                break
            fc = pdu[0]
            if fc == 3:
                addr, cnt = struct.unpack('>HH', pdu[1:5])
                vals = b''.join(struct.pack('>H', HOLDING.get(addr + i, 0)) for i in range(cnt))
                rsp = bytes([fc, len(vals)]) + vals
            elif fc == 4:
                rsp = bytes([fc, 2]) + struct.pack('>H', COILS.get(0, 0))
            elif fc == 5:
                addr, val = struct.unpack('>HH', pdu[1:5])
                on = 1 if val == 0xFF00 else 0
                COILS[addr] = on
                with open(LOG_PATH, 'a') as lf:
                    lf.write(f"unit={unit} addr={addr} val=0x{val:04X} on={on}\n")
                rsp = pdu
            else:
                rsp = bytes([fc | 0x80, 0x01])
            mbap = struct.pack('>HHHB', tx, proto, len(rsp) + 1, unit)
            conn.sendall(mbap + rsp)
    finally:
        conn.close()

srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(('127.0.0.1', int(sys.argv[1])))
srv.listen(8)
with open(sys.argv[2], 'w') as f:
    f.write('READY\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=handle, args=(c,), daemon=True).start()
PY

echo "=== 3. Starting Mock Modbus TCP Slave (MQTT Broker Offline) ==="
python3 /tmp/arca_edge_e2e/modbus_slave.py "$MB_PORT" "$SLAVE_READY" "$COIL_LOG" > /tmp/arca_edge_e2e/slave.log 2>&1 &
SLAVE_PID=$!
for _ in $(seq 1 40); do [ -f "$SLAVE_READY" ] && break; sleep 0.05; done

"$EDGE_BIN" \
  --port "$HTTP_PORT" \
  --db "$DB_PATH" \
  --modbus-host 127.0.0.1 \
  --modbus-port "$MB_PORT" \
  --mqtt-broker "127.0.0.1:${MQ_PORT}" \
  --poll-ms 120 \
  --format cbor \
  --device-id edge-gw-01 > /tmp/arca_edge_e2e/edge.log 2>&1 &
EDGE_PID=$!

echo "=== 4. Verifying Offline SQLite Store-and-Forward Queueing (queued_count > 0) ==="
python3 - "$HTTP_PORT" << 'PY'
import json, sys, time, urllib.request, urllib.error

base = f"http://127.0.0.1:{sys.argv[1]}"
health = None
for _ in range(50):
    try:
        with urllib.request.urlopen(f"{base}/health", timeout=2) as r:
            health = json.loads(r.read().decode())
            if health.get("queued_count", 0) >= 2:
                break
    except Exception:
        pass
    time.sleep(0.1)

assert health is not None, "ArcaEdge /health did not respond"
assert health["modbus_connected"] is True, health
assert health["mqtt_connected"] is False, health
assert health["queued_count"] >= 2, health
assert health["sent_count"] == 0, health

with urllib.request.urlopen(f"{base}/api/telemetry", timeout=2) as r:
    telem = json.loads(r.read().decode())
assert len(telem["items"]) >= 2, telem
assert telem["items"][0]["temp_x10"] == 264, telem["items"][0]
assert telem["items"][0]["pressure_kpa"] == 1013, telem["items"][0]

with urllib.request.urlopen(f"{base}/", timeout=2) as r:
    html = r.read().decode()
assert "ArcaEdge Industrial IoT Gateway" in html
print(f"Offline buffering verified: queued_count={health['queued_count']}, temp_x10=264")
PY

echo "=== 5. Starting MQTT Broker & Verifying Auto-Reconnect + CBOR Flush ==="
python3 "$ROOT_DIR/../libs/arca-mqtt/tests/mock_broker.py" "$MQ_PORT" "$BROKER_READY" > /tmp/arca_edge_e2e/broker.log 2>&1 &
BROKER_PID=$!
for _ in $(seq 1 40); do [ -f "$BROKER_READY" ] && break; sleep 0.05; done

python3 - "$MQ_PORT" "$HTTP_PORT" << 'PY'
import json, socket, struct, sys, time, urllib.request

mq_port = int(sys.argv[1])
http_port = int(sys.argv[2])

def enc_str(s):
    b = s.encode()
    return struct.pack('>H', len(b)) + b

def enc_pkt(hdr, body):
    rem = bytearray()
    x = len(body)
    while True:
        b = x % 128
        x //= 128
        if x > 0:
            b |= 0x80
        rem.append(b)
        if x == 0:
            break
    return bytes([hdr]) + bytes(rem) + body

def read_var_len(sock):
    mult, val = 1, 0
    for _ in range(4):
        d = sock.recv(1)
        if not d:
            return None
        b = d[0]
        val += (b & 0x7F) * mult
        if (b & 0x80) == 0:
            return val
        mult *= 128
    return None

def read_exact(sock, n):
    out = bytearray()
    while len(out) < n:
        c = sock.recv(n - len(out))
        if not c:
            raise EOFError("short read")
        out.extend(c)
    return bytes(out)

def dec_cbor(buf, pos=0):
    b0 = buf[pos]; pos += 1
    major, add = b0 >> 5, b0 & 0x1F
    if add < 24:
        val = add
    elif add == 24:
        val = buf[pos]; pos += 1
    elif add == 25:
        val = struct.unpack_from('>H', buf, pos)[0]; pos += 2
    elif add == 26:
        val = struct.unpack_from('>I', buf, pos)[0]; pos += 4
    elif add == 27:
        val = struct.unpack_from('>Q', buf, pos)[0]; pos += 8
    else:
        raise ValueError(f"unsupported CBOR add={add}")
    if major == 0:
        return val, pos
    if major == 1:
        return -1 - val, pos
    if major == 3:
        return buf[pos:pos+val].decode(), pos + val
    if major == 5:
        obj = {}
        for _ in range(val):
            k, pos = dec_cbor(buf, pos)
            v, pos = dec_cbor(buf, pos)
            obj[k] = v
        return obj, pos
    raise ValueError(f"unsupported CBOR major={major}")

sub = socket.create_connection(("127.0.0.1", mq_port), timeout=6)
sub.sendall(enc_pkt(0x10, enc_str("MQTT") + bytes([4, 2]) + struct.pack('>H', 30) + enc_str("edge-verifier")))
assert sub.recv(4) == b'\x20\x02\x00\x00'
sub.sendall(enc_pkt(0x82, struct.pack('>H', 1) + enc_str("edge/+/telemetry") + bytes([1])))
assert sub.recv(5)[:2] == b'\x90\x03'

received = []
deadline = time.time() + 6.0
while time.time() < deadline and len(received) < 2:
    b0 = sub.recv(1)
    if not b0:
        break
    rlen = read_var_len(sub)
    body = read_exact(sub, rlen) if rlen else b''
    if (b0[0] >> 4) == 3:
        tlen = struct.unpack_from('>H', body, 0)[0]
        topic = body[2:2+tlen].decode()
        pos = 2 + tlen
        qos = (b0[0] >> 1) & 3
        if qos > 0:
            pid = struct.unpack_from('>H', body, pos)[0]
            pos += 2
            sub.sendall(b'\x40\x02' + struct.pack('>H', pid))
        payload = body[pos:]
        decoded, _ = dec_cbor(payload, 0)
        assert decoded["device_id"] == "edge-gw-01", decoded
        assert decoded["temp_x10"] == 264, decoded
        assert decoded["pressure_kpa"] == 1013, decoded
        received.append((topic, decoded))

assert len(received) >= 2, f"expected >=2 flushed CBOR MQTT frames, got {len(received)}"
sub.close()

# Wait briefly for SQLite mark_sent & status update
health = None
for _ in range(30):
    with urllib.request.urlopen(f"http://127.0.0.1:{http_port}/health", timeout=2) as r:
        health = json.loads(r.read().decode())
        if health["mqtt_connected"] and health["queued_count"] == 0 and health["sent_count"] >= 2:
            break
    time.sleep(0.1)

assert health["mqtt_connected"] is True, health
assert health["queued_count"] == 0, health
assert health["sent_count"] >= 2, health
print(f"MQTT reconnect + CBOR flush verified: flushed={len(received)}, sent_count={health['sent_count']}, queued_count={health['queued_count']}")
PY

echo "=== 6. Testing Actuator API Validation (arca-validate) & Modbus Write Coil ==="
python3 - "$HTTP_PORT" "$COIL_LOG" << 'PY'
import json, sys, time, urllib.error, urllib.request

base = f"http://127.0.0.1:{sys.argv[1]}"
coil_log = sys.argv[2]

# Invalid unit (> 247) must fail validation with 400
req_bad = urllib.request.Request(
    f"{base}/api/actuators/coil",
    data=b'{"unit":999,"addr":0,"on":true}',
    headers={"Content-Type": "application/json"},
    method="POST",
)
try:
    urllib.request.urlopen(req_bad, timeout=2)
    raise AssertionError("expected HTTP 400 for invalid coil unit")
except urllib.error.HTTPError as e:
    assert e.code == 400, e.code
    err_body = json.loads(e.read().decode())
    assert err_body["ok"] is False

# Valid actuator command must write coil 0 on Modbus TCP slave
req_ok = urllib.request.Request(
    f"{base}/api/actuators/coil",
    data=b'{"unit":1,"addr":0,"on":true}',
    headers={"Content-Type": "application/json"},
    method="POST",
)
with urllib.request.urlopen(req_ok, timeout=2) as r:
    assert r.status == 200
    body = json.loads(r.read().decode())
    assert body["ok"] is True and body["addr"] == 0 and body["on"] is True, body

with open(coil_log) as f:
    log_text = f.read()
assert "unit=1 addr=0 val=0xFF00 on=1" in log_text, log_text
print("Modbus coil write + arca-validate verified!")
PY

echo "=== 7. Testing JSON Telemetry Mode Smoke Check ==="
kill "$EDGE_PID" 2>/dev/null || true
wait "$EDGE_PID" 2>/dev/null || true
EDGE_PID=""

"$EDGE_BIN" \
  --port 19086 \
  --db /tmp/arca_edge_e2e/edge_json.db \
  --modbus-host 127.0.0.1 \
  --modbus-port "$MB_PORT" \
  --mqtt-broker "127.0.0.1:${MQ_PORT}" \
  --poll-ms 120 \
  --format json \
  --device-id edge-json-02 > /tmp/arca_edge_e2e/edge_json.log 2>&1 &
EDGE_JSON_PID=$!

python3 - "$MQ_PORT" << 'PY'
import json, socket, struct, sys, time, urllib.request

for _ in range(30):
    try:
        with urllib.request.urlopen("http://127.0.0.1:19086/health", timeout=2) as r:
            h = json.loads(r.read().decode())
            if h.get("sent_count", 0) >= 1 and h.get("format") == "json":
                print("JSON telemetry mode verified!")
                sys.exit(0)
    except Exception:
        pass
    time.sleep(0.1)
raise AssertionError("JSON telemetry mode did not publish within timeout")
PY

echo "PASS: ArcaEdge Industrial IoT Gateway E2E verified (0 extern fn, <= 400 lines/file)!"
