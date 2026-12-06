#include "lumbung_common.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>

void lbg_resp_json(LbgResp* resp, int status, const char* json) {
    resp->status = status;
    snprintf(resp->content_type, sizeof(resp->content_type), "application/json");
    size_t len = strlen(json);
    resp->body = (uint8_t*)malloc(len + 1);
    memcpy(resp->body, json, len);
    resp->body[len] = '\0';
    resp->body_len = len;
    resp->owns_body = true;
}

void lbg_resp_text(LbgResp* resp, int status, const char* text) {
    resp->status = status;
    snprintf(resp->content_type, sizeof(resp->content_type), "text/plain");
    size_t len = strlen(text);
    resp->body = (uint8_t*)malloc(len + 1);
    memcpy(resp->body, text, len);
    resp->body[len] = '\0';
    resp->body_len = len;
    resp->owns_body = true;
}

void lbg_resp_error(LbgResp* resp, int status, const char* msg) {
    LbgBuf out;
    lbg_buf_init(&out);
    lbg_buf_adds(&out, "{\"error\":");
    lbg_buf_add_json_str(&out, msg);
    lbg_buf_addc(&out, '}');
    lbg_resp_json(resp, status, out.data);
    lbg_buf_free(&out);
}

static bool try_serve_static(const char* path, LbgResp* resp) {
    if (strstr(path, "..") != NULL) return false;
    char fpath[1024];
    if (strcmp(path, "/") == 0) {
        snprintf(fpath, sizeof(fpath), "%s/index.html", g_lbg_static_dir);
    } else {
        snprintf(fpath, sizeof(fpath), "%s%s", g_lbg_static_dir, path);
    }
    struct stat st;
    if (stat(fpath, &st) != 0 || S_ISDIR(st.st_mode)) {
        // SPA fallback if no file extension
        if (strchr(path, '.') == NULL) {
            snprintf(fpath, sizeof(fpath), "%s/index.html", g_lbg_static_dir);
            if (stat(fpath, &st) != 0 || S_ISDIR(st.st_mode)) return false;
        } else {
            return false;
        }
    }
    FILE* f = fopen(fpath, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return false; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz + 1);
    size_t rd = (sz > 0) ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    resp->status = 200;
    snprintf(resp->content_type, sizeof(resp->content_type), "%s", arca_web_mime_type(fpath));
    resp->body = buf;
    resp->body_len = rd;
    resp->owns_body = true;
    return true;
}

static const char* status_text(int s) {
    switch (s) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        default: return "Internal Server Error";
    }
}

static void extract_header(const char* hdrs, const char* name, char* out, size_t out_sz) {
    out[0] = '\0';
    size_t nlen = strlen(name);
    const char* p = hdrs;
    while (*p) {
        const char* eol = strstr(p, "\r\n");
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        if (llen > nlen + 1 && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char* val = p + nlen + 1;
            while (*val == ' ' || *val == '\t') val++;
            size_t vlen = (size_t)((p + llen) - val);
            if (vlen >= out_sz) vlen = out_sz - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            return;
        }
        if (!eol) break;
        p = eol + 2;
    }
}

static void send_all(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void handle_client(int cfd) {
    size_t cap = 8192;
    size_t total = 0;
    uint8_t* raw = (uint8_t*)malloc(cap);
    if (!raw) { close(cfd); return; }

    char* hdr_end = NULL;
    while (1) {
        if (total + 4096 >= cap) {
            cap *= 2;
            uint8_t* nb = (uint8_t*)realloc(raw, cap);
            if (!nb) { free(raw); close(cfd); return; }
            raw = nb;
        }
        ssize_t n = recv(cfd, raw + total, 4096, 0);
        if (n <= 0) break;
        total += (size_t)n;
        raw[total] = '\0';
        hdr_end = strstr((char*)raw, "\r\n\r\n");
        if (hdr_end) break;
        if (total > 65536) break;
    }

    if (!hdr_end) {
        free(raw);
        close(cfd);
        return;
    }

    size_t hdr_len = (size_t)(hdr_end - (char*)raw) + 4;
    *hdr_end = '\0';

    char cl_str[32] = {0};
    extract_header((char*)raw, "Content-Length", cl_str, sizeof(cl_str));
    size_t content_len = cl_str[0] ? (size_t)strtoull(cl_str, NULL, 10) : 0;

    while (total - hdr_len < content_len) {
        size_t need = content_len - (total - hdr_len);
        if (total + need + 1 >= cap) {
            cap = total + need + 4096;
            uint8_t* nb = (uint8_t*)realloc(raw, cap);
            if (!nb) { free(raw); close(cfd); return; }
            raw = nb;
        }
        ssize_t n = recv(cfd, raw + total, need, 0);
        if (n <= 0) break;
        total += (size_t)n;
    }

    LbgReq req;
    memset(&req, 0, sizeof(req));

    // Parse request line
    char* line_end = strstr((char*)raw, "\r\n");
    if (line_end) *line_end = '\0';
    char url[4096] = "/";
    sscanf((char*)raw, "%15s %4095s", req.method, url);
    char* qm = strchr(url, '?');
    if (qm) {
        *qm = '\0';
        snprintf(req.query, sizeof(req.query), "%s", qm + 1);
    }
    snprintf(req.path, sizeof(req.path), "%s", url);

    if (line_end) {
        const char* hdrs = line_end + 2;
        extract_header(hdrs, "Authorization", req.auth_header, sizeof(req.auth_header));
        extract_header(hdrs, "Content-Type", req.content_type, sizeof(req.content_type));
        extract_header(hdrs, "Accept", req.accept, sizeof(req.accept));
        extract_header(hdrs, "Origin", req.origin, sizeof(req.origin));
    }

    req.body = raw + hdr_len;
    req.body_len = (total >= hdr_len + content_len) ? content_len : (total - hdr_len);

    LbgResp resp;
    memset(&resp, 0, sizeof(resp));
    resp.status = 404;
    snprintf(resp.content_type, sizeof(resp.content_type), "application/json");

    if (strcmp(req.method, "OPTIONS") == 0) {
        resp.status = 204;
        resp.body = NULL;
        resp.body_len = 0;
    } else if (strcmp(req.path, "/health") == 0) {
        lbg_resp_json(&resp, 200, "{\"status\":\"ok\"}");
    } else if (strcmp(req.path, "/api/metrics") == 0) {
        lbg_handle_metrics(&req, &resp);
    } else if (strncmp(req.path, "/api/auth", 9) == 0) {
        lbg_handle_auth(&req, &resp);
    } else if (strncmp(req.path, "/api/buckets", 12) == 0) {
        lbg_handle_buckets(&req, &resp);
    } else if (strncmp(req.path, "/api/keys", 9) == 0) {
        lbg_handle_keys(&req, &resp);
    } else if (strncmp(req.path, "/api/shares", 11) == 0) {
        lbg_handle_shares(&req, &resp);
    } else if (strncmp(req.path, "/api/lifecycle", 14) == 0) {
        lbg_handle_lifecycle(&req, &resp);
    } else if (strncmp(req.path, "/objects/", 9) == 0) {
        lbg_handle_objects(&req, &resp);
    } else if (!try_serve_static(req.path, &resp)) {
        lbg_resp_text(&resp, 404, "Not Found");
    }

    char hdr_buf[2048];
    int hlen = snprintf(hdr_buf, sizeof(hdr_buf),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, PUT, PATCH, DELETE, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Authorization, Content-Type, Accept\r\n"
        "%s"
        "Connection: close\r\n\r\n",
        resp.status, status_text(resp.status),
        resp.content_type, resp.body_len, resp.extra_headers);

    send_all(cfd, (const uint8_t*)hdr_buf, (size_t)hlen);
    if (resp.body && resp.body_len > 0) {
        send_all(cfd, resp.body, resp.body_len);
    }
    if (resp.owns_body && resp.body) free(resp.body);
    free(raw);
    close(cfd);
    arca_request_arena_reset();
}

int32_t lumbung_serve(int32_t port) {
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

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(sfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(sfd);
        return -1;
    }
    if (listen(sfd, 128) < 0) {
        close(sfd);
        return -1;
    }

    printf("LumbungS3 (Arca v0.2026.12) listening on http://0.0.0.0:%d\n", port);
    fflush(stdout);

    while (1) {
        int cfd = accept(sfd, NULL, NULL);
        if (cfd >= 0) {
            handle_client(cfd);
        }
    }
    close(sfd);
    return 0;
}
