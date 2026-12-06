#ifndef LUMBUNG_COMMON_H
#define LUMBUNG_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <unistd.h>

// External functions from arca-sqlite & arca-crypto & arca-web
extern void* arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(void* db, const char* sql);
extern void* arca_sqlite_prepare(void* db, const char* sql);
extern int32_t arca_sqlite_bind_i64(void* stmt, int32_t idx, int64_t val);
extern int32_t arca_sqlite_bind_str(void* stmt, int32_t idx, const char* txt);
extern int32_t arca_sqlite_step(void* stmt);
extern int32_t arca_sqlite_reset(void* stmt);
extern int64_t arca_sqlite_col_i64(void* stmt, int32_t col);
extern const char* arca_sqlite_col_str(void* stmt, int32_t col);
extern int32_t arca_sqlite_col_is_null(void* stmt, int32_t col);
extern int32_t arca_sqlite_finalize(void* stmt);
extern void arca_sqlite_close(void* db);

extern uint64_t arca_csprng_u64(void);
extern int32_t arca_csprng_bytes(uint8_t* out, size_t len);
extern const char* arca_crypto_sha256_hex(const char* input);
extern const char* arca_web_mime_type(const char* path);
extern void arca_request_arena_reset(void);

// Dynamic string buffer
typedef struct {
    char* data;
    size_t len;
    size_t cap;
} LbgBuf;

static inline void lbg_buf_init(LbgBuf* b) {
    b->cap = 512;
    b->data = (char*)malloc(b->cap);
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

static inline void lbg_buf_free(LbgBuf* b) {
    if (b->data) free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static inline void lbg_buf_ensure(LbgBuf* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t new_cap = b->cap * 2;
    while (new_cap < b->len + extra + 1) new_cap *= 2;
    char* n = (char*)realloc(b->data, new_cap);
    if (n) {
        b->data = n;
        b->cap = new_cap;
    }
}

static inline void lbg_buf_append(LbgBuf* b, const char* s, size_t n) {
    if (!s || n == 0) return;
    lbg_buf_ensure(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static inline void lbg_buf_adds(LbgBuf* b, const char* s) {
    if (!s) return;
    lbg_buf_append(b, s, strlen(s));
}

static inline void lbg_buf_addc(LbgBuf* b, char c) {
    lbg_buf_ensure(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

static inline void lbg_buf_add_json_str(LbgBuf* b, const char* s) {
    if (!s) {
        lbg_buf_adds(b, "null");
        return;
    }
    lbg_buf_addc(b, '"');
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') lbg_buf_adds(b, "\\\"");
        else if (c == '\\') lbg_buf_adds(b, "\\\\");
        else if (c == '\n') lbg_buf_adds(b, "\\n");
        else if (c == '\r') lbg_buf_adds(b, "\\r");
        else if (c == '\t') lbg_buf_adds(b, "\\t");
        else if (c < 0x20) {
            char tmp[8];
            snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            lbg_buf_adds(b, tmp);
        } else {
            lbg_buf_addc(b, (char)c);
        }
    }
    lbg_buf_addc(b, '"');
}

// HTTP Request & Response context
typedef struct {
    char method[16];
    char path[2048];
    char query[2048];
    char auth_header[1024];
    char content_type[256];
    char accept[256];
    char origin[256];
    const uint8_t* body;
    size_t body_len;
} LbgReq;

typedef struct {
    int status;
    char content_type[128];
    char extra_headers[1024];
    uint8_t* body;
    size_t body_len;
    bool owns_body;
} LbgResp;

typedef struct {
    bool authenticated;
    char username[128];
    char role[32];
    char user_id[128]; // empty string if null (master admin)
    bool is_admin_null_user;
} LbgUser;

// Global config
extern void* g_lbg_db;
extern char g_lbg_storage_dir[512];
extern char g_lbg_static_dir[512];
extern int64_t g_lbg_start_ms;

// DB module
int lbg_db_init(const char* db_path);
int lbg_mkdir_p(const char* path);

// Auth & Crypto module
void lbg_uuid_v4(char* out, size_t out_sz);
void lbg_sha256_bytes_hex(const uint8_t* data, size_t len, char* out_hex);
int lbg_auth_verify_req(const LbgReq* req, LbgUser* out_user);
int lbg_auth_require_superadmin(const LbgReq* req, LbgUser* out_user);
int lbg_verify_presigned_url(const char* bucket, const char* key, const char* expires_str, const char* sig);
void lbg_sign_presigned_url(const char* bucket, const char* key, int64_t expires_ms, char* out_sig);
void lbg_handle_auth(const LbgReq* req, LbgResp* resp);

// JSON extraction helpers
bool lbg_json_get_str(const char* json, const char* key, char* out, size_t out_sz);
bool lbg_json_get_i64(const char* json, const char* key, int64_t* out);
bool lbg_query_get(const char* query, const char* key, char* out, size_t out_sz);
void lbg_url_decode(const char* src, char* dst, size_t dst_sz);

// Storage, Buckets, Objects, Keys, Shares, Lifecycle, Metrics
void lbg_handle_metrics(const LbgReq* req, LbgResp* resp);
void lbg_handle_buckets(const LbgReq* req, LbgResp* resp);
void lbg_handle_objects(const LbgReq* req, LbgResp* resp);
void lbg_handle_keys(const LbgReq* req, LbgResp* resp);
void lbg_handle_shares(const LbgReq* req, LbgResp* resp);
void lbg_handle_lifecycle(const LbgReq* req, LbgResp* resp);

// Response helpers
void lbg_resp_json(LbgResp* resp, int status, const char* json);
void lbg_resp_text(LbgResp* resp, int status, const char* text);
void lbg_resp_error(LbgResp* resp, int status, const char* msg);

#endif
