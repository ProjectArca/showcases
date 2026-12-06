#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ARCA_REPO="${ARCA_REPO:-$ROOT_DIR/../arca}"
ARCA_CLI="${ARCA_CLI:-$ARCA_REPO/target/debug/arca-cli}"
RTR_DIR="$ROOT_DIR/examples/my-ai-router"

if [ ! -x "$ARCA_CLI" ]; then
  (cd "$ARCA_REPO" && cargo build -p arca-cli)
fi

rm -rf /tmp/rtr_e2e_data "$RTR_DIR/arca.lock"
mkdir -p /tmp/rtr_e2e_data/dist
echo '<html><body>MyAiRouter Dashboard</body></html>' > /tmp/rtr_e2e_data/dist/index.html

echo "=== 1. Building MyAiRouter (resolving Git deps into ~/.arca/pkg + arca.lock) ==="
(cd "$ARCA_REPO" && "$ARCA_CLI" build "$RTR_DIR/src/main.arca")

python3 - << 'PYEOF' > /tmp/rtr_upstream.log 2>&1 &
import http.server, json, time
class UpstreamHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get('Content-Length', 0))
        body = json.loads(self.rfile.read(length) or b'{}')
        if body.get('stream'):
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.end_headers()
            for tok in ['Hello', ' from', ' Arca!']:
                chunk = json.dumps({"id":"chatcmpl-1","object":"chat.completion.chunk","choices":[{"index":0,"delta":{"content":tok}}]})
                self.wfile.write(f"data: {chunk}\n\n".encode())
                self.wfile.flush()
                time.sleep(0.01)
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()
        else:
            resp = {"id":"chatcmpl-arca","object":"chat.completion","model":body.get("model","gpt-4o-mini"),"choices":[{"index":0,"message":{"role":"assistant","content":f"Arca router OK ({body.get('model','')})"},"finish_reason":"stop"}],"usage":{"prompt_tokens":12,"completion_tokens":5,"total_tokens":17}}
            out = json.dumps(resp).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(out)))
            self.end_headers()
            self.wfile.write(out)
    def log_message(self, format, *args):
        pass
http.server.HTTPServer(('127.0.0.1', 19099), UpstreamHandler).serve_forever()
PYEOF
UP_PID=$!

mv "$ARCA_REPO/build/output" /tmp/myairouter_bin
PORT=20129 \
MYAIROUTER_DB_PATH=/tmp/rtr_e2e_data/myairouter.db \
MYAIROUTER_STATIC_DIR=/tmp/rtr_e2e_data/dist \
MYAIROUTER_RATE_LIMIT=5 \
/tmp/myairouter_bin > /tmp/rtr_e2e.log 2>&1 &
RTR_PID=$!
trap 'kill "$UP_PID" "$RTR_PID" 2>/dev/null || true' EXIT
sleep 0.5

BASE="http://127.0.0.1:20129"
curl -sf "$BASE/api/health" | grep -q '"status":"ok"'
curl -sf "$BASE/" | grep -q 'MyAiRouter Dashboard'

curl -sf -X PUT "$BASE/api/settings" -d '{"requireLogin":true}' | grep -q 'updated'
API_KEY=$(curl -sf -X POST "$BASE/api/keys" -d '{"name":"e2e-key"}' | python3 -c "import sys,json; print(json.load(sys.stdin)['key'])")
test "$(curl -s -o /dev/null -w "%{http_code}" -X POST "$BASE/v1/chat/completions" -d '{"model":"gpt-4o-mini"}')" = "401"

curl -sf -X POST "$BASE/api/providers" -d '{"provider":"openai","authType":"apikey","name":"dead-primary","priority":1,"baseUrl":"http://127.0.0.1:19999/v1","apiKey":"sk-dead"}' | grep -q 'created'
curl -sf -X POST "$BASE/api/providers" -d '{"provider":"openai","authType":"apikey","name":"live-fallback","priority":2,"baseUrl":"http://127.0.0.1:19099/v1","apiKey":"sk-live"}' | grep -q 'created'
curl -sf -X POST "$BASE/api/providers" -d '{"provider":"anthropic","authType":"apikey","name":"anthropic-primary","priority":1,"baseUrl":"http://127.0.0.1:19099/v1","apiKey":"sk-ant"}' | grep -q 'created'

curl -sf -X POST "$BASE/v1/chat/completions" -H "Authorization: Bearer $API_KEY" -d '{"model":"openai/gpt-4o-mini","messages":[{"role":"user","content":"ping"}]}' | grep -q 'Arca router OK'
curl -sf -X POST "$BASE/v1/chat/completions" -H "Authorization: Bearer $API_KEY" -d '{"model":"anthropic/claude-3-5-sonnet","messages":[{"role":"user","content":"ping-ant"}]}' | grep -q 'anthropic/claude-3-5-sonnet'
SSE_OUT=$(curl -sf -N -X POST "$BASE/v1/chat/completions" -H "Authorization: Bearer $API_KEY" -d '{"model":"openai/gpt-4o-mini","stream":true,"messages":[{"role":"user","content":"stream"}]}')
echo "$SSE_OUT" | grep -q 'Hello'
echo "$SSE_OUT" | grep -q '\[DONE\]'

curl -sf "$BASE/api/usage/stats" | grep -q '"totalRequests":3'
curl -sf "$BASE/api/usage/charts" | grep -q '"requests":2'
curl -sf "$BASE/api/traces" | grep -q '"fallbackCount":1'
curl -sf -X POST "$BASE/api/provider-nodes" -d '{"type":"openai","name":"node-1"}' | grep -q 'created'
curl -sf -X POST "$BASE/api/config/import" -d '{"imported":true}' | grep -q 'imported'

# Trigger rate limiter (limit=5: 4 /v1/chat/completions hits above incl. 401; 5th passes, 6th returns 429)
curl -sf -X POST "$BASE/v1/chat/completions" -H "Authorization: Bearer $API_KEY" -d '{"model":"anthropic/claude-3-5-sonnet"}' >/dev/null
test "$(curl -s -o /dev/null -w "%{http_code}" -X POST "$BASE/v1/chat/completions" -H "Authorization: Bearer $API_KEY" -d '{"model":"anthropic/claude-3-5-sonnet"}')" = "429"
WAL_MODE=$(sqlite3 /tmp/rtr_e2e_data/myairouter.db "PRAGMA journal_mode;")
test "$WAL_MODE" = "wal"
echo "PASS: Full-feature MyAiRouter E2E test verified!"
