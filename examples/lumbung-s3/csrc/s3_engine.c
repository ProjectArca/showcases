#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>

extern int64_t arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(int64_t handle, const char* sql);
extern int64_t arca_sqlite_prepare(int64_t handle, const char* sql);
extern int32_t arca_sqlite_bind_i64(int64_t stmt_h, int32_t idx, int64_t val);
extern int32_t arca_sqlite_bind_str(int64_t stmt_h, int32_t idx, const char* text);
extern int32_t arca_sqlite_step(int64_t stmt_h);
extern int64_t arca_sqlite_col_i64(int64_t stmt_h, int32_t col);
extern const char* arca_sqlite_col_str(int64_t stmt_h, int32_t col);
extern void arca_sqlite_finalize(int64_t stmt_h);
extern const char* arca_crypto_sha256_hex(const char* input);
extern void* arca_request_arena(void);
extern void arca_request_arena_reset(void);

static int64_t g_s3_db = 0;

int32_t lumbung_s3_init_db(const char* db_path) {
    g_s3_db = arca_sqlite_open(db_path);
    if (!g_s3_db) return -1;
    arca_sqlite_exec(g_s3_db, "CREATE TABLE IF NOT EXISTS buckets (name TEXT PRIMARY KEY);");
    arca_sqlite_exec(g_s3_db, "CREATE TABLE IF NOT EXISTS objects (bucket TEXT NOT NULL, key TEXT NOT NULL, etag TEXT NOT NULL, size INTEGER NOT NULL, path TEXT NOT NULL, PRIMARY KEY(bucket, key));");
    mkdir("/tmp/lumbung_s3_data", 0755);
    return 0;
}

static void send_http(int fd, int status, const char* reason, const char* ctype, const char* body, size_t blen) {
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        status, reason, ctype, blen);
    if (hlen > 0) write(fd, hdr, (size_t)hlen);
    if (blen > 0 && body) write(fd, body, blen);
}

static void handle_s3_conn(int cfd) {
    (void)arca_request_arena();
    int cflags = fcntl(cfd, F_GETFL, 0);
    if (cflags >= 0) fcntl(cfd, F_SETFL, cflags & ~O_NONBLOCK);

    char* buf = (char*)malloc(65536);
    if (!buf) { close(cfd); return; }
    ssize_t total = 0;
    while (total < 65535) {
        ssize_t n = read(cfd, buf + total, (size_t)(65535 - total));
        if (n <= 0) break;
        total += n;
        buf[total] = '\0';
        const char* hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) {
            const char* cl = strcasestr(buf, "Content-Length:");
            size_t clen = (cl && cl < hdr_end) ? (size_t)strtoull(cl + 15, NULL, 10) : 0;
            size_t have = (size_t)(total - ((hdr_end + 4) - buf));
            if (have >= clen) break;
        }
    }
    if (total <= 0) { free(buf); arca_request_arena_reset(); close(cfd); return; }

    char method[16] = {0}, url[512] = {0};
    sscanf(buf, "%15s %511s", method, url);
    const char* hdr_end = strstr(buf, "\r\n\r\n");
    const char* body = hdr_end ? (hdr_end + 4) : "";
    size_t body_len = hdr_end ? (size_t)(total - (body - buf)) : 0;

    // Split path into /:bucket or /:bucket/:key
    char bucket[128] = {0}, key[256] = {0};
    const char* p = url[0] == '/' ? (url + 1) : url;
    const char* slash = strchr(p, '/');
    if (slash) {
        size_t bl = (size_t)(slash - p);
        if (bl >= sizeof(bucket)) bl = sizeof(bucket) - 1;
        memcpy(bucket, p, bl);
        snprintf(key, sizeof(key), "%s", slash + 1);
    } else {
        snprintf(bucket, sizeof(bucket), "%s", p);
    }

    if (strcmp(method, "GET") == 0 && bucket[0] == '\0') {
        // List buckets
        char resp[4096];
        size_t pos = (size_t)snprintf(resp, sizeof(resp), "[");
        int64_t st = arca_sqlite_prepare(g_s3_db, "SELECT name FROM buckets ORDER BY name;");
        int first = 1;
        while (st && arca_sqlite_step(st) == 1 && pos + 200 < sizeof(resp)) {
            pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "%s\"%s\"", first ? "" : ",", arca_sqlite_col_str(st, 0));
            first = 0;
        }
        if (st) arca_sqlite_finalize(st);
        pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "]");
        send_http(cfd, 200, "OK", "application/json", resp, pos);
    } else if (strcmp(method, "PUT") == 0 && bucket[0] != '\0' && key[0] == '\0') {
        // Create bucket
        int64_t st = arca_sqlite_prepare(g_s3_db, "INSERT OR IGNORE INTO buckets (name) VALUES (?);");
        if (st) { arca_sqlite_bind_str(st, 1, bucket); arca_sqlite_step(st); arca_sqlite_finalize(st); }
        char resp[256];
        int rlen = snprintf(resp, sizeof(resp), "{\"bucket\":\"%s\",\"status\":\"created\"}", bucket);
        send_http(cfd, 201, "Created", "application/json", resp, (size_t)rlen);
    } else if (strcmp(method, "PUT") == 0 && bucket[0] != '\0' && key[0] != '\0') {
        // Upload object + SHA-256 ETag
        char* tmp_str = (char*)malloc(body_len + 1);
        memcpy(tmp_str, body, body_len);
        tmp_str[body_len] = '\0';
        const char* etag = arca_crypto_sha256_hex(tmp_str);
        free(tmp_str);

        char fpath[512];
        snprintf(fpath, sizeof(fpath), "/tmp/lumbung_s3_data/%s_%s", bucket, key);
        FILE* fp = fopen(fpath, "wb");
        if (fp) { fwrite(body, 1, body_len, fp); fclose(fp); }

        int64_t st = arca_sqlite_prepare(g_s3_db, "INSERT OR REPLACE INTO objects (bucket, key, etag, size, path) VALUES (?, ?, ?, ?, ?);");
        if (st) {
            arca_sqlite_bind_str(st, 1, bucket);
            arca_sqlite_bind_str(st, 2, key);
            arca_sqlite_bind_str(st, 3, etag);
            arca_sqlite_bind_i64(st, 4, (int64_t)body_len);
            arca_sqlite_bind_str(st, 5, fpath);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
        }
        char resp[512];
        int rlen = snprintf(resp, sizeof(resp), "{\"bucket\":\"%s\",\"key\":\"%s\",\"etag\":\"%s\",\"size\":%zu}", bucket, key, etag, body_len);
        send_http(cfd, 201, "Created", "application/json", resp, (size_t)rlen);
    } else if (strcmp(method, "GET") == 0 && bucket[0] != '\0' && key[0] != '\0') {
        // Download object
        char fpath[512] = {0};
        int found = 0;
        int64_t st = arca_sqlite_prepare(g_s3_db, "SELECT path FROM objects WHERE bucket = ? AND key = ?;");
        if (st) {
            arca_sqlite_bind_str(st, 1, bucket);
            arca_sqlite_bind_str(st, 2, key);
            if (arca_sqlite_step(st) == 1) {
                snprintf(fpath, sizeof(fpath), "%s", arca_sqlite_col_str(st, 0));
                found = 1;
            }
            arca_sqlite_finalize(st);
        }
        if (!found) {
            send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"Not Found\"}", 21);
        } else {
            FILE* fp = fopen(fpath, "rb");
            if (!fp) {
                send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"File Missing\"}", 24);
            } else {
                fseek(fp, 0, SEEK_END);
                long fsz = ftell(fp);
                fseek(fp, 0, SEEK_SET);
                char* data = (char*)malloc((size_t)fsz + 1);
                fread(data, 1, (size_t)fsz, fp);
                fclose(fp);
                send_http(cfd, 200, "OK", "application/octet-stream", data, (size_t)fsz);
                free(data);
            }
        }
    } else if (strcmp(method, "DELETE") == 0 && bucket[0] != '\0' && key[0] != '\0') {
        char fpath[512] = {0};
        int64_t sel = arca_sqlite_prepare(g_s3_db, "SELECT path FROM objects WHERE bucket = ? AND key = ?;");
        if (sel) {
            arca_sqlite_bind_str(sel, 1, bucket);
            arca_sqlite_bind_str(sel, 2, key);
            if (arca_sqlite_step(sel) == 1) snprintf(fpath, sizeof(fpath), "%s", arca_sqlite_col_str(sel, 0));
            arca_sqlite_finalize(sel);
        }
        if (fpath[0]) unlink(fpath);
        int64_t del = arca_sqlite_prepare(g_s3_db, "DELETE FROM objects WHERE bucket = ? AND key = ?;");
        if (del) {
            arca_sqlite_bind_str(del, 1, bucket);
            arca_sqlite_bind_str(del, 2, key);
            arca_sqlite_step(del);
            arca_sqlite_finalize(del);
        }
        send_http(cfd, 200, "OK", "application/json", "{\"deleted\":true}", 16);
    } else {
        send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"Not Found\"}", 21);
    }

    free(buf);
    arca_request_arena_reset();
    close(cfd);
}

int32_t lumbung_s3_serve(int32_t port) {
    signal(SIGPIPE, SIG_IGN);
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return -1;
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) < 0) { close(srv); return -1; }
    if (listen(srv, 1024) < 0) { close(srv); return -1; }
    printf("LumbungS3 listening on 127.0.0.1:%d\n", port);
    fflush(stdout);
    while (1) {
        int cfd = accept(srv, NULL, NULL);
        if (cfd >= 0) handle_s3_conn(cfd);
    }
    return 0;
}
