#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern int64_t arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(int64_t handle, const char* sql);
extern int64_t arca_sqlite_prepare(int64_t handle, const char* sql);
extern int32_t arca_sqlite_bind_i64(int64_t stmt_h, int32_t idx, int64_t val);
extern int32_t arca_sqlite_bind_str(int64_t stmt_h, int32_t idx, const char* text);
extern int32_t arca_sqlite_step(int64_t stmt_h);
extern int64_t arca_sqlite_col_i64(int64_t stmt_h, int32_t col);
extern const char* arca_sqlite_col_str(int64_t stmt_h, int32_t col);
extern void arca_sqlite_finalize(int64_t stmt_h);
extern uint64_t arca_csprng_u64(void);
extern const char* arca_crypto_sha256_hex(const char* input);
extern int32_t arca_web_register_route(const char* method, const char* pattern, void* cb);

static int64_t g_db = 0;

static const char* handle_post_object(const char* method, const char* path, const char* body, int32_t* out_status) {
    (void)method;
    static char resp[2048];
    const char* name = strrchr(path, '/');
    name = (name && name[1]) ? (name + 1) : "unnamed";
    const char* payload = body ? body : "";
    size_t sz = strlen(payload);

    const char* digest = arca_crypto_sha256_hex(payload);
    uint64_t rnd = arca_csprng_u64();
    char id[32];
    snprintf(id, sizeof(id), "%016llx", (unsigned long long)rnd);

    mkdir("/tmp/lumbung_data", 0755);
    char fpath[256];
    snprintf(fpath, sizeof(fpath), "/tmp/lumbung_data/%s", id);
    FILE* fp = fopen(fpath, "wb");
    if (fp) {
        fwrite(payload, 1, sz, fp);
        fclose(fp);
    }

    int64_t stmt = arca_sqlite_prepare(g_db, "INSERT INTO objects (id, filename, sha256, size) VALUES (?, ?, ?, ?);");
    if (stmt) {
        arca_sqlite_bind_str(stmt, 1, id);
        arca_sqlite_bind_str(stmt, 2, name);
        arca_sqlite_bind_str(stmt, 3, digest);
        arca_sqlite_bind_i64(stmt, 4, (int64_t)sz);
        arca_sqlite_step(stmt);
        arca_sqlite_finalize(stmt);
    }

    *out_status = 201;
    snprintf(resp, sizeof(resp),
        "{\"id\":\"%s\",\"filename\":\"%s\",\"sha256\":\"%s\",\"size\":%zu}",
        id, name, digest, sz);
    return resp;
}

static const char* handle_list_objects(const char* method, const char* path, const char* body, int32_t* out_status) {
    (void)method; (void)path; (void)body;
    static char resp[65536];
    size_t pos = 0;
    pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "[");
    int64_t stmt = arca_sqlite_prepare(g_db, "SELECT id, filename, sha256, size FROM objects ORDER BY rowid ASC;");
    int first = 1;
    if (stmt) {
        while (arca_sqlite_step(stmt) == 1 && pos + 512 < sizeof(resp)) {
            const char* id = arca_sqlite_col_str(stmt, 0);
            const char* fn = arca_sqlite_col_str(stmt, 1);
            const char* sha = arca_sqlite_col_str(stmt, 2);
            int64_t sz = arca_sqlite_col_i64(stmt, 3);
            pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos,
                "%s{\"id\":\"%s\",\"filename\":\"%s\",\"sha256\":\"%s\",\"size\":%lld}",
                first ? "" : ",", id, fn, sha, (long long)sz);
            first = 0;
        }
        arca_sqlite_finalize(stmt);
    }
    snprintf(resp + pos, sizeof(resp) - pos, "]");
    *out_status = 200;
    return resp;
}

int32_t lumbung_init_routes(int64_t db_handle) {
    g_db = db_handle;
    arca_web_register_route("POST", "/objects/:name", (void*)handle_post_object);
    arca_web_register_route("GET", "/objects", (void*)handle_list_objects);
    return 0;
}
