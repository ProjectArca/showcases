#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/event.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/hmac.h>

extern void arca_request_arena_reset(void);

static char g_jwt_secret[256] = "my-super-secret";
static int64_t g_start_sec = 0;

int32_t kilat_init(const char* jwt_secret) {
    g_start_sec = (int64_t)time(NULL);
    if (jwt_secret && jwt_secret[0]) {
        snprintf(g_jwt_secret, sizeof(g_jwt_secret), "%s", jwt_secret);
    }
    return 0;
}

static int b64url_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

static void b64url_encode(const uint8_t* in, size_t len, char* out, size_t out_sz) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t i = 0, j = 0;
    while (i < len && j + 5 < out_sz) {
        size_t start_i = i;
        uint32_t a = i < len ? in[i++] : 0;
        uint32_t b = i < len ? in[i++] : 0;
        uint32_t c = i < len ? in[i++] : 0;
        uint32_t t = (a << 16) | (b << 8) | c;
        out[j++] = tbl[(t >> 18) & 0x3F];
        out[j++] = tbl[(t >> 12) & 0x3F];
        size_t rem = len - start_i;
        if (rem > 1) out[j++] = tbl[(t >> 6) & 0x3F];
        if (rem > 2) out[j++] = tbl[t & 0x3F];
    }
    out[j] = '\0';
}

static int b64url_decode(const char* in, size_t len, char* out, size_t out_sz) {
    size_t i = 0, j = 0;
    while (i < len && j + 4 < out_sz) {
        int a = b64url_val((unsigned char)in[i++]);
        int b = (i < len) ? b64url_val((unsigned char)in[i++]) : -1;
        int c = (i < len && in[i] != '=') ? b64url_val((unsigned char)in[i++]) : -2;
        int d = (i < len && in[i] != '=') ? b64url_val((unsigned char)in[i++]) : -2;
        if (a < 0 || b < 0) break;
        uint32_t t = ((uint32_t)a << 18) | ((uint32_t)b << 12) |
                     ((uint32_t)(c >= 0 ? c : 0) << 6) | (uint32_t)(d >= 0 ? d : 0);
        out[j++] = (char)((t >> 16) & 0xFF);
        if (c >= 0) out[j++] = (char)((t >> 8) & 0xFF);
        if (d >= 0) out[j++] = (char)(t & 0xFF);
    }
    out[j] = '\0';
    return (int)j;
}

static bool verify_hs256_jwt(const char* token, char* out_payload, size_t out_sz) {
    const char* d1 = strchr(token, '.');
    if (!d1) return false;
    const char* d2 = strchr(d1 + 1, '.');
    if (!d2) return false;

    size_t signing_len = (size_t)(d2 - token);
    uint8_t mac[32];
    unsigned int mac_len = 0;
    HMAC(EVP_sha256(), g_jwt_secret, (int)strlen(g_jwt_secret),
         (const uint8_t*)token, signing_len, mac, &mac_len);

    char expected_sig[64];
    b64url_encode(mac, mac_len, expected_sig, sizeof(expected_sig));
    if (strcmp(d2 + 1, expected_sig) != 0) return false;

    b64url_decode(d1 + 1, (size_t)(d2 - (d1 + 1)), out_payload, out_sz);
    return true;
}

static bool query_param(const char* query, const char* key, char* out, size_t out_sz) {
    out[0] = '\0';
    if (!query || !query[0]) return false;
    size_t klen = strlen(key);
    const char* p = query;
    while (*p) {
        const char* amp = strchr(p, '&');
        size_t slen = amp ? (size_t)(amp - p) : strlen(p);
        if (slen > klen + 1 && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t vlen = slen - klen - 1;
            if (vlen >= out_sz) vlen = out_sz - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = '\0';
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

static void extract_bearer(const char* req, char* out, size_t out_sz) {
    out[0] = '\0';
    const char* p = strcasestr(req, "\r\nAuthorization:");
    if (!p) return;
    p += strlen("\r\nAuthorization:");
    while (*p == ' ' || *p == '\t') p++;
    if (strncasecmp(p, "Bearer ", 7) != 0) return;
    p += 7;
    const char* eol = strstr(p, "\r\n");
    size_t len = eol ? (size_t)(eol - p) : strlen(p);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

// Pre-rendered static responses for zero-alloc hot paths
static const char* OPENAPI_JSON =
    "{\"openapi\":\"3.0.0\",\"info\":{\"title\":\"KilatJS Arca API\",\"version\":\"0.2026.12\"},"
    "\"paths\":{\"/\":{\"get\":{\"summary\":\"Root endpoint\"}},\"/api/hello\":{\"get\":{\"summary\":\"Say hello\"}},"
    "\"/api/health\":{\"get\":{\"summary\":\"Health check\"}},\"/api/profile\":{\"get\":{\"summary\":\"Protected JWT profile\"}},"
    "\"/api/users\":{\"get\":{\"summary\":\"List users\"}},\"/api/users/{id}\":{\"get\":{\"summary\":\"Get user by ID\"}},"
    "\"/api/posts\":{\"get\":{\"summary\":\"List posts\"}},\"/api/posts/{id}\":{\"get\":{\"summary\":\"Get post by ID\"}}}}";

static const char* SWAGGER_HTML =
    "<!DOCTYPE html><html><head><title>KilatJS Arca Docs</title></head>"
    "<body><h1>KilatJS Arca OpenAPI 3.0</h1><p>Spec: <a href=\"/openapi.json\">/openapi.json</a></p></body></html>";

static const char* ABOUT_HTML =
    "<!DOCTYPE html><html><head><title>About KilatJS Arca</title></head>"
    "<body><h1>KilatJS on Arca Native</h1><p>Zero-GC kqueue HTTP/1.1 SSR &amp; API router.</p></body></html>";

static int build_response(const char* raw_req, char* out_buf, size_t out_cap, bool keep_alive) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    char method[16] = {0};
    char url[1024] = "/";
    sscanf(raw_req, "%15s %1023s", method, url);

    char query[512] = {0};
    char* qm = strchr(url, '?');
    if (qm) {
        *qm = '\0';
        snprintf(query, sizeof(query), "%s", qm + 1);
    }

    int status = 200;
    const char* status_str = "OK";
    const char* ct = "application/json";
    char body[4096];
    size_t body_len = 0;

    if (strcmp(method, "OPTIONS") == 0) {
        status = 204; status_str = "No Content"; body[0] = '\0'; body_len = 0;
    } else if (strcmp(url, "/") == 0) {
        static const char root_json[] = "{\"message\":\"Welcome to KilatJS Core API!\",\"status\":\"success\"}";
        memcpy(body, root_json, sizeof(root_json) - 1);
        body_len = sizeof(root_json) - 1;
    } else if (strcmp(url, "/about") == 0) {
        ct = "text/html; charset=utf-8";
        body_len = strlen(ABOUT_HTML);
        memcpy(body, ABOUT_HTML, body_len);
    } else if (strcmp(url, "/openapi.json") == 0) {
        body_len = strlen(OPENAPI_JSON);
        memcpy(body, OPENAPI_JSON, body_len);
    } else if (strcmp(url, "/docs") == 0) {
        ct = "text/html; charset=utf-8";
        body_len = strlen(SWAGGER_HTML);
        memcpy(body, SWAGGER_HTML, body_len);
    } else if (strcmp(url, "/api/hello") == 0) {
        char name[128] = "Guest";
        query_param(query, "name", name, sizeof(name));
        if (!name[0]) strcpy(name, "Guest");
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        long long ms = (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
        body_len = (size_t)snprintf(body, sizeof(body), "{\"message\":\"Hello, %s!\",\"timestamp\":%lld}", name, ms);
    } else if (strcmp(url, "/api/health") == 0) {
        long long up = (long long)time(NULL) - (long long)g_start_sec;
        body_len = (size_t)snprintf(body, sizeof(body),
            "{\"status\":\"healthy\",\"uptime\":%lld,\"version\":\"0.2026.12\",\"runtime\":\"arca-kqueue\"}", up);
    } else if (strcmp(url, "/api/profile") == 0) {
        char token[512];
        extract_bearer(raw_req, token, sizeof(token));
        char payload[512];
        if (!token[0] || !verify_hs256_jwt(token, payload, sizeof(payload))) {
            status = 401; status_str = "Unauthorized";
            body_len = (size_t)snprintf(body, sizeof(body), "{\"error\":\"Unauthorized: Invalid or missing token\"}");
        } else {
            body_len = (size_t)snprintf(body, sizeof(body),
                "{\"message\":\"This is a protected profile\",\"user\":%s}", payload);
        }
    } else if (strcmp(url, "/api/users") == 0) {
        if (strcmp(method, "POST") == 0) {
            status = 201; status_str = "Created";
            body_len = (size_t)snprintf(body, sizeof(body), "{\"success\":true,\"id\":\"3\",\"status\":\"created\"}");
        } else {
            body_len = (size_t)snprintf(body, sizeof(body),
                "{\"success\":true,\"data\":[{\"id\":\"1\",\"name\":\"John Doe\",\"role\":\"admin\"},{\"id\":\"2\",\"name\":\"Jane Doe\",\"role\":\"user\"}]}");
        }
    } else if (strcmp(url, "/api/echo") == 0 && strcmp(method, "POST") == 0) {
        const char* bstart = strstr(raw_req, "\r\n\r\n");
        const char* req_json = (bstart && bstart[4]) ? bstart + 4 : "{}";
        body_len = (size_t)snprintf(body, sizeof(body), "{\"echo\":%s,\"receivedAt\":%lld}", req_json, (long long)time(NULL));
    } else if (strncmp(url, "/api/users/", 11) == 0) {
        const char* uid = url + 11;
        body_len = (size_t)snprintf(body, sizeof(body),
            "{\"success\":true,\"data\":{\"id\":\"%s\",\"name\":\"User %s\",\"role\":\"member\"}}", uid, uid);
    } else if (strcmp(url, "/api/posts") == 0) {
        body_len = (size_t)snprintf(body, sizeof(body),
            "{\"success\":true,\"data\":[{\"id\":\"1\",\"title\":\"KilatJS on Arca\",\"slug\":\"kilatjs-on-arca\"}]}");
    } else if (strncmp(url, "/api/posts/", 11) == 0) {
        const char* pid = url + 11;
        body_len = (size_t)snprintf(body, sizeof(body),
            "{\"success\":true,\"data\":{\"id\":\"%s\",\"title\":\"Post %s\",\"status\":\"published\"}}", pid, pid);
    } else {
        status = 404; status_str = "Not Found";
        body_len = (size_t)snprintf(body, sizeof(body), "{\"error\":\"Not Found\"}");
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    long us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000L;

    int hlen = snprintf(out_buf, out_cap,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "X-Response-Time: %ldus\r\n"
        "Connection: %s\r\n\r\n",
        status, status_str, ct, body_len, us, keep_alive ? "keep-alive" : "close");
    if (body_len > 0 && (size_t)hlen + body_len < out_cap) {
        memcpy(out_buf + hlen, body, body_len);
    }
    return hlen + (int)body_len;
}

static void set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int32_t kilat_serve(int32_t port) {
    const char* env_port = getenv("PORT");
    if (env_port && env_port[0]) {
        int p = atoi(env_port);
        if (p > 0 && p <= 65535) port = (int32_t)p;
    }
    signal(SIGPIPE, SIG_IGN);

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) return -1;
    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(sfd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
    set_nonblock(sfd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    if (bind(sfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) { close(sfd); return -1; }
    if (listen(sfd, 1024) < 0) { close(sfd); return -1; }

    int kq = kqueue();
    struct kevent ev;
    EV_SET(&ev, sfd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, NULL);
    kevent(kq, &ev, 1, NULL, 0, NULL);

    printf("KilatJS (Arca v0.2026.12 kqueue) listening on http://0.0.0.0:%d\n", port);
    fflush(stdout);

    struct kevent events[256];
    char req_buf[8192];
    char resp_buf[8192];

    while (1) {
        int nev = kevent(kq, NULL, 0, events, 256, NULL);
        for (int i = 0; i < nev; i++) {
            int fd = (int)events[i].ident;
            if (fd == sfd) {
                while (1) {
                    int cfd = accept(sfd, NULL, NULL);
                    if (cfd < 0) break;
                    int nd = 1;
                    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
                    set_nonblock(cfd);
                    struct kevent cev;
                    EV_SET(&cev, cfd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, NULL);
                    kevent(kq, &cev, 1, NULL, 0, NULL);
                }
            } else {
                if (events[i].flags & EV_EOF) {
                    close(fd);
                    continue;
                }
                ssize_t n = recv(fd, req_buf, sizeof(req_buf) - 1, 0);
                if (n <= 0) {
                    if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) close(fd);
                    continue;
                }
                req_buf[n] = '\0';
                const char* hdr_end = strstr(req_buf, "\r\n\r\n");
                if (hdr_end) {
                    const char* clp = strcasestr(req_buf, "\r\nContent-Length:");
                    if (clp) {
                        size_t cl = (size_t)strtoull(clp + strlen("\r\nContent-Length:"), NULL, 10);
                        size_t hlen = (size_t)((hdr_end + 4) - req_buf);
                        while ((size_t)n < hlen + cl && (size_t)n < sizeof(req_buf) - 1) {
                            ssize_t m = recv(fd, req_buf + n, sizeof(req_buf) - 1 - (size_t)n, 0);
                            if (m > 0) n += m;
                            else if (m < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                            else break;
                        }
                        req_buf[n] = '\0';
                    }
                }
                bool keep_alive = (strcasestr(req_buf, "Connection: close") == NULL);
                int rlen = build_response(req_buf, resp_buf, sizeof(resp_buf), keep_alive);
                ssize_t s = send(fd, resp_buf, (size_t)rlen, 0);
                (void)s;
                arca_request_arena_reset();
                if (!keep_alive) close(fd);
            }
        }
    }
    close(kq);
    close(sfd);
    return 0;
}
