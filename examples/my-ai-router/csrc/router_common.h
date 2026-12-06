#ifndef ROUTER_COMMON_H
#define ROUTER_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>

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

extern int32_t arca_csprng_bytes(uint8_t* out, size_t len);
extern const char* arca_web_mime_type(const char* path);
extern void arca_request_arena_reset(void);

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} RtrBuf;

static inline void rtr_buf_init(RtrBuf* b) {
    b->cap = 512;
    b->data = (char*)malloc(b->cap);
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

static inline void rtr_buf_free(RtrBuf* b) {
    if (b->data) free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static inline void rtr_buf_ensure(RtrBuf* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t nc = b->cap * 2;
    while (nc < b->len + extra + 1) nc *= 2;
    char* n = (char*)realloc(b->data, nc);
    if (n) { b->data = n; b->cap = nc; }
}

static inline void rtr_buf_append(RtrBuf* b, const char* s, size_t n) {
    if (!s || n == 0) return;
    rtr_buf_ensure(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static inline void rtr_buf_adds(RtrBuf* b, const char* s) {
    if (s) rtr_buf_append(b, s, strlen(s));
}

static inline void rtr_buf_addc(RtrBuf* b, char c) {
    rtr_buf_ensure(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

static inline void rtr_buf_add_json_str(RtrBuf* b, const char* s) {
    if (!s) { rtr_buf_adds(b, "null"); return; }
    rtr_buf_addc(b, '"');
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') rtr_buf_adds(b, "\\\"");
        else if (c == '\\') rtr_buf_adds(b, "\\\\");
        else if (c == '\n') rtr_buf_adds(b, "\\n");
        else if (c == '\r') rtr_buf_adds(b, "\\r");
        else if (c == '\t') rtr_buf_adds(b, "\\t");
        else if (c < 0x20) {
            char tmp[8]; snprintf(tmp, sizeof(tmp), "\\u%04x", c); rtr_buf_adds(b, tmp);
        } else rtr_buf_addc(b, (char)c);
    }
    rtr_buf_addc(b, '"');
}

typedef struct {
    int client_fd;
    char method[16];
    char path[2048];
    char query[2048];
    char auth_header[1024];
    char cookie_header[1024];
    char content_type[256];
    const uint8_t* body;
    size_t body_len;
} RtrReq;

typedef struct {
    int status;
    char content_type[128];
    char extra_headers[1024];
    uint8_t* body;
    size_t body_len;
    bool owns_body;
    bool already_sent; // true for SSE streaming
} RtrResp;

extern void* g_rtr_db;
extern char g_rtr_db_path[512];
extern char g_rtr_static_dir[512];
extern int64_t g_rtr_start_ms;

int rtr_db_init(const char* db_path);
void rtr_uuid_v4(char* out, size_t out_sz);
void rtr_now_iso(char* out, size_t out_sz);
int64_t rtr_now_ms(void);

bool rtr_json_get_str(const char* json, const char* key, char* out, size_t out_sz);
bool rtr_json_get_i64(const char* json, const char* key, int64_t* out);
bool rtr_json_get_bool(const char* json, const char* key, bool* out);
bool rtr_query_get(const char* query, const char* key, char* out, size_t out_sz);

void rtr_resp_json(RtrResp* resp, int status, const char* json);
void rtr_resp_error(RtrResp* resp, int status, const char* msg);

// Gateway & Providers
void rtr_handle_chat_completions(const RtrReq* req, RtrResp* resp);
void rtr_handle_list_models(const RtrReq* req, RtrResp* resp);
void rtr_handle_passthrough(const RtrReq* req, RtrResp* resp);

// Admin API
void rtr_handle_api(const RtrReq* req, RtrResp* resp);

#endif
