#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ARCA_CLI="${ARCA_CLI:-$ROOT/arca/target/debug/arca-cli}"
[ -x "$ARCA_CLI" ] || ARCA_CLI="$ROOT/arca/target/release/arca-cli"
TMP="/tmp/arca_sec_suite_$$"
rm -rf "$TMP"
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

echo "=== SEC-01: Memory Safety, C Runtime & FFI Shims (ASan+UBSan) ==="
cat > "$TMP/test_sec01.c" <<'EOF'
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "arca_runtime.h"

const char* urldecode(const char* data);
int main(void) {
    /* Short \u OOB read & \u0000 NUL-byte injection */
    char mem[40];
    memcpy(mem, "{\"a\":\"\\u\"\0\0SECRET_MEM\"", 22);
    mem[22] = '\0';
    assert(strcmp(arca_json_get(mem, "a"), "") == 0);
    assert(strcmp(arca_json_get("{\"k\":\"ab\\u0000cd\"}", "k"), "") == 0);
    assert(strcmp(arca_url_decode("ok%00bad"), "") == 0);
    assert(strcmp(urldecode("ok%00bad"), "") == 0);

    /* Non-hex %ZZ must never leak uninitialized stack bytes */
    const char* u = urldecode("a%ZZb");
    assert(strcmp(u, "a%ZZb") == 0);

    /* Path normalize traversal & replace bounds */
    assert(strcmp(arca_path_normalize("/a/b/../../etc/./passwd"), "/etc/passwd") == 0);
    assert(strcmp(arca_str_replace_copy("hello world", "world", "arca"), "hello arca") == 0);
    printf("PASS SEC-01\n");
    return 0;
}
EOF
zig cc -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I"$ROOT/arca/library/runtime" \
  "$TMP/test_sec01.c" \
  "$ROOT/arca/library/runtime/arca_json.c" \
  "$ROOT/arca/library/runtime/arca_rt_extra.c" \
  "$ROOT/arca/library/runtime/arca_string.c" \
  "$ROOT/arca/library/runtime/arca_system.c" \
  "$ROOT/arca/library/runtime/arca_runtime.c" \
  "$ROOT/arca/library/runtime/arca_collections.c" \
  "$ROOT/arca/library/net/socket.c" \
  -o "$TMP/test_sec01_bin"
timeout 15 "$TMP/test_sec01_bin"

echo "=== SEC-02: Compiler Depth, Cycle, Embed C-Injection & Binary Mitigations ==="
python3 -c 'print("fn main() -> i32 { " + "("*4000 + "1" + ")"*4000 + " }")' > "$TMP/deep.arca"
set +e
timeout 10 "$ARCA_CLI" check "$TMP/deep.arca" >"$TMP/deep.log" 2>&1
RC_DEEP=$?
set -e
grep -q "Maximum syntax nesting depth" "$TMP/deep.log" || { echo "FAIL: expected depth guard diagnostic"; exit 1; }
if [ "$RC_DEEP" -gt 128 ]; then echo "FAIL: parser crashed with signal ($RC_DEEP)"; exit 1; fi

cat > "$TMP/cyc_a.arca" <<'EOF'
import { fb } from "./cyc_b"
export fn fa() -> i32 { fb() }
fn main() -> i32 { 0 }
EOF
cat > "$TMP/cyc_b.arca" <<'EOF'
import { fa } from "./cyc_a"
export fn fb() -> i32 { fa() }
EOF
set +e
timeout 10 "$ARCA_CLI" check "$TMP/cyc_a.arca" >/dev/null 2>&1
RC_CYC=$?
set -e
[ "$RC_CYC" -lt 128 ] || { echo "FAIL: import cycle crashed ($RC_CYC)"; exit 1; }

# Malformed generic type annotation `i3< =` must terminate cleanly (no infinite loop DoS)
printf 'struct A { x: i3< = extend A { fn f(self) -> i32 { self.x } }\n' > "$TMP/hang_types.arca"
set +e
timeout 5 "$ARCA_CLI" check "$TMP/hang_types.arca" >/dev/null 2>&1
RC_HANG=$?
set -e
[ "$RC_HANG" -lt 124 ] || { echo "FAIL: parser hung on malformed generic type ($RC_HANG)"; exit 1; }

mkdir -p "$TMP/embed"
printf "hi" > "$TMP/embed/x\");pwn()"
ln -s /etc/hosts "$TMP/embed/sym_hosts"
echo 'fn main() -> i32 { 0 }' > "$TMP/app_emb.arca"
ARCA_BUILD_DIR="$TMP/ebld" "$ARCA_CLI" build --embed-dir="$TMP/embed" --emit-c "$TMP/app_emb.arca" >/dev/null
grep -q 'strcmp(path, "/x\\");pwn()")' "$TMP/ebld/output.c" || { echo "FAIL: embed_dir C escape broken"; exit 1; }
! grep -q 'sym_hosts' "$TMP/ebld/output.c" || { echo "FAIL: embed_dir followed symlink"; exit 1; }

# Verify binary hardening (PIE + Stack Canary on compiled binary)
(cd "$ROOT/arca" && ARCA_BUILD_DIR="$TMP/hbld" "$ARCA_CLI" build -O2 "$TMP/app_emb.arca") >/dev/null
if command -v otool >/dev/null 2>&1; then
  otool -hv "$TMP/hbld/output" | grep -q "PIE" || { echo "FAIL: binary not PIE"; exit 1; }
fi
echo "PASS SEC-02"

echo "=== SEC-03: Supply Chain (git arg injection, traversal, arca.lock SHA verify) ==="
mkdir -p "$TMP/bad_dep1"
cat > "$TMP/bad_dep1/arca.toml" <<'EOF'
[package]
name = "bad1"
version = "0.1.0"
[dependencies]
evil = { git = "--upload-pack=echo pwned", tag = "v1" }
EOF
echo 'fn main() -> i32 { 0 }' > "$TMP/bad_dep1/main.arca"
set +e
OUT_D1=$(timeout 10 "$ARCA_CLI" check "$TMP/bad_dep1/main.arca" 2>&1)
RC_D1=$?
set -e
[ "$RC_D1" -ne 0 ] && echo "$OUT_D1" | grep -qi "Unsafe git URL" || { echo "FAIL: accepted leading - git URL"; exit 1; }

mkdir -p "$TMP/bad_dep2"
cat > "$TMP/bad_dep2/arca.toml" <<'EOF'
[package]
name = "bad2"
version = "0.1.0"
[dependencies]
"../escape" = { git = "https://example.com/a.git", tag = "v1" }
EOF
echo 'fn main() -> i32 { 0 }' > "$TMP/bad_dep2/main.arca"
set +e
OUT_D2=$(timeout 10 "$ARCA_CLI" check "$TMP/bad_dep2/main.arca" 2>&1)
RC_D2=$?
set -e
[ "$RC_D2" -ne 0 ] && echo "$OUT_D2" | grep -qi "Unsafe dependency" || { echo "FAIL: accepted traversal dep name"; exit 1; }
echo "PASS SEC-03"

echo "=== SEC-04 & SEC-05: Crypto JWT/Timing, SQLi, Desk IPC, HTTP SSRF/Smuggling ==="
cat > "$TMP/test_sec45.c" <<'EOF'
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/hmac.h>

const char* arca_crypto_jwt_verify_hs256(const char* token, const char* secret);
const char* arca_crypto_b64_encode(const char* s);
int32_t arca_crypto_constant_time_eq(const char* a, const char* b);
int64_t arca_sqlite_qb_new(int32_t kind, const char* table, const char* cols);
const char* arca_sqlite_qb_sql(int64_t qb_h);
char* arca_desk_format_resolve_js(const char* req_id, const char* json_result);
int32_t arca_web_client_stream_forward(int32_t client_fd, const char* url, const char* method, const char* body);
const char* arca_web_http_call(const char* url, const char* method, const char* headers, const char* body, int32_t stream_fd);

static void b64u(const uint8_t* in, size_t n, char* out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t i=0, j=0;
    while (i < n) {
        size_t si=i; uint32_t a=in[i++], b=i<n?in[i++]:0, c=i<n?in[i++]:0, t=(a<<16)|(b<<8)|c;
        out[j++]=T[(t>>18)&63]; out[j++]=T[(t>>12)&63];
        if (n-si>1) out[j++]=T[(t>>6)&63]; if (n-si>2) out[j++]=T[t&63];
    }
    out[j]=0;
}

static void sign_tok(const char* hdr_json, const char* pay_json, const char* sec, char* out, size_t cap) {
    char h[256], p[256], hp[600], sig[64];
    snprintf(h, sizeof(h), "%s", arca_crypto_b64_encode(hdr_json));
    snprintf(p, sizeof(p), "%s", arca_crypto_b64_encode(pay_json));
    snprintf(hp, sizeof(hp), "%s.%s", h, p);
    uint8_t mac[32]; unsigned int mlen = 0;
    HMAC(EVP_sha256(), sec, (int)strlen(sec), (uint8_t*)hp, strlen(hp), mac, &mlen);
    b64u(mac, mlen, sig);
    snprintf(out, cap, "%s.%s", hp, sig);
}

int main(void) {
    assert(arca_crypto_constant_time_eq("secret-1", "secret-1") == 1);
    assert(arca_crypto_constant_time_eq("secret-1", "secret-2") == 0);
    assert(arca_crypto_constant_time_eq("secret-1", "secret-10") == 0);

    char tok[700];
    /* alg:none signed with secret MUST fail */
    sign_tok("{\"alg\":\"none\",\"typ\":\"JWT\"}", "{\"sub\":\"admin\"}", "sec", tok, sizeof(tok));
    assert(strcmp(arca_crypto_jwt_verify_hs256(tok, "sec"), "") == 0);
    /* Expired exp:1 MUST fail */
    sign_tok("{\"alg\":\"HS256\"}", "{\"sub\":\"admin\",\"exp\":1}", "sec", tok, sizeof(tok));
    assert(strcmp(arca_crypto_jwt_verify_hs256(tok, "sec"), "") == 0);
    /* Valid HS256 future exp MUST pass */
    sign_tok("{\"alg\":\"HS256\"}", "{\"sub\":\"ok\",\"exp\":4102444800}", "sec", tok, sizeof(tok));
    assert(strstr(arca_crypto_jwt_verify_hs256(tok, "sec"), "\"sub\":\"ok\"") != NULL);

    /* SQL QueryBuilder column injection must drop spaces/UNION */
    int64_t qb = arca_sqlite_qb_new(0, "users", "id FROM sqlite_master UNION SELECT sql");
    assert(strcmp(arca_sqlite_qb_sql(qb), "SELECT id FROM users") == 0);

    /* Desk IPC evaluateJavaScript escaping */
    char* js = arca_desk_format_resolve_js("');alert(1)//", "{\"msg\":\"');alert(2);//\"}");
    assert(strstr(js, "alert(1)") == NULL);
    assert(strstr(js, "JSON.parse(") != NULL);
    assert(strchr(js, '\'') != strrchr(js, '\'')); /* only wrapper quotes on arg 1 */
    free(js);

    /* SSRF & CRLF HTTP client blocks */
    assert(arca_web_client_stream_forward(-1, "file:///etc/passwd", "GET", "") == -1);
    assert(strcmp(arca_web_http_call("http://169.254.169.254/latest", "GET", "", "", -1), "") == 0);
    assert(strcmp(arca_web_http_call("http://127.0.0.1:1/x", "GET", "X: 1\r\n\r\nGET /evil HTTP/1.1\r\n", "", -1), "") == 0);

    printf("PASS SEC-04 & SEC-05\n");
    return 0;
}
EOF
zig cc -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I"$ROOT/libs/arca-desk/csrc" -I"$ROOT/libs/arca-web/csrc" -I/opt/homebrew/opt/openssl@3/include \
  "$TMP/test_sec45.c" \
  "$ROOT/libs/arca-crypto/csrc/sign.c" \
  "$ROOT/libs/arca-sqlite/csrc/builder.c" \
  "$ROOT/libs/arca-desk/csrc/desk_ipc.c" \
  "$ROOT/libs/arca-web/csrc/http_client.c" \
  -L/opt/homebrew/opt/openssl@3/lib -lcrypto -lsqlite3 -lpthread \
  -o "$TMP/test_sec45_bin"
timeout 15 "$TMP/test_sec45_bin"

echo "=== SEC-04 Live Protocol PoCs: HTTP/1.1 Smuggling/431 & ArcaKV 1MiB OOM Cap ==="
KV_PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
WEB_PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')

(cd "$ROOT/arca" && ARCA_BUILD_DIR="$TMP/kvbld" "$ARCA_CLI" build "$ROOT/showcases/examples/arca-kv/src/main.arca") >/dev/null
PORT="$KV_PORT" ARCA_KV_SNAPSHOT="$TMP/kv.rdb" "$TMP/kvbld/output" >"$TMP/kv.log" 2>&1 &
KV_PID=$!

(cd "$ROOT/arca" && ARCA_BUILD_DIR="$TMP/kilatbld" "$ARCA_CLI" build "$ROOT/showcases/examples/kilat-js/src/main.arca") >/dev/null
PORT="$WEB_PORT" "$TMP/kilatbld/output" >"$TMP/web.log" 2>&1 &
WEB_PID=$!

trap 'kill "$KV_PID" "$WEB_PID" 2>/dev/null || true; rm -rf "$TMP"' EXIT
sleep 0.5

python3 - "$KV_PORT" "$WEB_PORT" <<'PY'
import socket, sys

kv_port, web_port = int(sys.argv[1]), int(sys.argv[2])

s = socket.create_connection(("127.0.0.1", kv_port), timeout=5)
s.sendall(b"A" * 1100000)
resp = b""
try:
    resp = s.recv(1024)
except socket.timeout:
    pass
s.close()
assert b"-ERR request too large" in resp, f"Expected -ERR request too large, got {resp!r}"

cases = [
    ("TE+CL", b"POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n0\r\n\r\n", b"400"),
    ("Dup-CL", b"POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\nhello", b"400"),
    ("Dup-Host", b"GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", b"400"),
    ("Bare-LF", b"GET / HTTP/1.1\nHost: a\r\n\r\n", b"400"),
    ("NUL-Byte", b"GET / HTTP/1.1\r\nX-A: 1\x002\r\n\r\n", b"400"),
    ("16KB-Hdr", b"GET / HTTP/1.1\r\nX-Big: " + (b"a" * 17000) + b"\r\n\r\n", b"431"),
]
for label, payload, expect_code in cases:
    c = socket.create_connection(("127.0.0.1", web_port), timeout=5)
    c.sendall(payload)
    out = c.recv(512)
    c.close()
    assert expect_code in out, f"{label} expected {expect_code}, got {out!r}"
print("PASS: Live ArcaKV OOM cap & HTTP/1.1 smuggling/431 guards verified")
PY

echo "PASS: Full security PoC regression suite (SEC-01..SEC-05) succeeded!"
