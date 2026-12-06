#include "router_common.h"
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <openssl/ssl.h>
#include <openssl/err.h>

typedef struct {
    char id[128];
    char provider[64];
    char api_key[256];
    char base_url[512];
    int64_t priority;
} RtrConn;

static bool parse_url(const char* url, char* scheme, char* host, int* port, char* path) {
    snprintf(scheme, 16, "http");
    *port = 80;
    snprintf(path, 512, "/");
    const char* p = strstr(url, "://");
    if (p) {
        size_t slen = (size_t)(p - url);
        if (slen >= 16) slen = 15;
        memcpy(scheme, url, slen);
        scheme[slen] = '\0';
        p += 3;
    } else {
        p = url;
    }
    if (strcmp(scheme, "https") == 0) *port = 443;

    const char* slash = strchr(p, '/');
    char hostport[256];
    if (slash) {
        size_t hlen = (size_t)(slash - p);
        if (hlen >= sizeof(hostport)) hlen = sizeof(hostport) - 1;
        memcpy(hostport, p, hlen);
        hostport[hlen] = '\0';
        snprintf(path, 512, "%s", slash);
    } else {
        snprintf(hostport, sizeof(hostport), "%s", p);
    }

    char* colon = strchr(hostport, ':');
    if (colon) {
        *colon = '\0';
        *port = atoi(colon + 1);
    }
    snprintf(host, 256, "%s", hostport);
    return host[0] != '\0';
}

static int connect_tcp(const char* host, int port) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo* rp = res; rp != NULL; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv = { 15, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int upstream_http_call(
    const char* url,
    const char* method,
    const char* auth_hdr,
    const char* extra_hdrs,
    const char* body,
    size_t body_len,
    bool stream_to_client,
    int client_fd,
    int* out_status,
    RtrBuf* out_body
) {
    char scheme[16], host[256], path[512];
    int port = 80;
    if (!parse_url(url, scheme, host, &port, path)) return -1;

    int fd = connect_tcp(host, port);
    if (fd < 0) return -1;

    SSL_CTX* ctx = NULL;
    SSL* ssl = NULL;
    if (strcmp(scheme, "https") == 0) {
        ctx = SSL_CTX_new(TLS_client_method());
        ssl = SSL_new(ctx);
        SSL_set_tlsext_host_name(ssl, host);
        SSL_set_fd(ssl, fd);
        if (SSL_connect(ssl) <= 0) {
            SSL_free(ssl);
            SSL_CTX_free(ctx);
            close(fd);
            return -1;
        }
    }

    RtrBuf req;
    rtr_buf_init(&req);
    char line[1024];
    snprintf(line, sizeof(line), "%s %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n",
        method, path, host, body_len);
    rtr_buf_adds(&req, line);
    if (auth_hdr && auth_hdr[0]) {
        rtr_buf_adds(&req, auth_hdr);
        rtr_buf_adds(&req, "\r\n");
    }
    if (extra_hdrs && extra_hdrs[0]) rtr_buf_adds(&req, extra_hdrs);
    rtr_buf_adds(&req, "\r\n");
    if (body && body_len > 0) rtr_buf_append(&req, body, body_len);

    size_t sent = 0;
    while (sent < req.len) {
        ssize_t n = ssl ? SSL_write(ssl, req.data + sent, (int)(req.len - sent))
                        : send(fd, req.data + sent, req.len - sent, 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
    rtr_buf_free(&req);

    // Read response
    RtrBuf raw;
    rtr_buf_init(&raw);
    char chunk[4096];
    bool headers_parsed = false;
    int status = 502;
    size_t hdr_end_pos = 0;

    while (1) {
        ssize_t n = ssl ? SSL_read(ssl, chunk, sizeof(chunk))
                        : recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        rtr_buf_append(&raw, chunk, (size_t)n);

        if (!headers_parsed) {
            char* he = strstr(raw.data, "\r\n\r\n");
            if (he) {
                headers_parsed = true;
                hdr_end_pos = (size_t)(he - raw.data) + 4;
                sscanf(raw.data, "HTTP/%*s %d", &status);
                *out_status = status;

                if (stream_to_client && status >= 200 && status < 300) {
                    const char* sse_hdr =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/event-stream\r\n"
                        "Cache-Control: no-cache\r\n"
                        "Connection: close\r\n"
                        "Access-Control-Allow-Origin: *\r\n\r\n";
                    send(client_fd, sse_hdr, strlen(sse_hdr), 0);
                    if (raw.len > hdr_end_pos) {
                        send(client_fd, raw.data + hdr_end_pos, raw.len - hdr_end_pos, 0);
                    }
                }
            }
        } else if (stream_to_client && status >= 200 && status < 300) {
            send(client_fd, chunk, (size_t)n, 0);
        }
    }

    if (ssl) { SSL_shutdown(ssl); SSL_free(ssl); }
    if (ctx) SSL_CTX_free(ctx);
    close(fd);

    if (!headers_parsed) {
        rtr_buf_free(&raw);
        return -1;
    }

    if (out_body) {
        rtr_buf_append(out_body, raw.data + hdr_end_pos, raw.len - hdr_end_pos);
    }
    rtr_buf_free(&raw);
    return 0;
}

static bool authenticate_gateway(const RtrReq* req, char* out_key) {
    out_key[0] = '\0';
    // Check requireLogin in settings
    bool require_login = false;
    void* st = arca_sqlite_prepare(g_rtr_db, "SELECT data FROM settings WHERE id = 1");
    if (arca_sqlite_step(st) == 1) {
        const char* sdata = arca_sqlite_col_str(st, 0);
        rtr_json_get_bool(sdata, "requireLogin", &require_login);
    }
    arca_sqlite_finalize(st);

    if (strncmp(req->auth_header, "Bearer ", 7) == 0) {
        const char* key = req->auth_header + 7;
        snprintf(out_key, 128, "%s", key);
        if (!require_login) return true;
        void* kst = arca_sqlite_prepare(g_rtr_db, "SELECT isActive FROM apiKeys WHERE key = ? AND isActive = 1 LIMIT 1");
        arca_sqlite_bind_str(kst, 1, key);
        int rc = arca_sqlite_step(kst);
        arca_sqlite_finalize(kst);
        return rc == 1;
    }

    if (!require_login) {
        snprintf(out_key, 128, "guest");
        return true;
    }
    return false;
}

static int load_connections_for_provider(const char* provider, RtrConn* out_conns, int max_conns) {
    void* st = NULL;
    if (provider && provider[0]) {
        st = arca_sqlite_prepare(g_rtr_db,
            "SELECT id, provider, priority, data FROM providerConnections WHERE provider = ? AND isActive = 1 ORDER BY priority ASC");
        arca_sqlite_bind_str(st, 1, provider);
    } else {
        st = arca_sqlite_prepare(g_rtr_db,
            "SELECT id, provider, priority, data FROM providerConnections WHERE isActive = 1 ORDER BY priority ASC");
    }
    int count = 0;
    while (count < max_conns && arca_sqlite_step(st) == 1) {
        RtrConn* c = &out_conns[count];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "%s", arca_sqlite_col_str(st, 0));
        snprintf(c->provider, sizeof(c->provider), "%s", arca_sqlite_col_str(st, 1));
        c->priority = arca_sqlite_col_i64(st, 2);
        const char* data = arca_sqlite_col_str(st, 3);
        rtr_json_get_str(data, "apiKey", c->api_key, sizeof(c->api_key));
        rtr_json_get_str(data, "baseUrl", c->base_url, sizeof(c->base_url));
        if (!c->base_url[0]) {
            if (strcmp(c->provider, "openai") == 0) snprintf(c->base_url, sizeof(c->base_url), "https://api.openai.com/v1");
            else if (strcmp(c->provider, "anthropic") == 0) snprintf(c->base_url, sizeof(c->base_url), "https://api.anthropic.com/v1");
            else if (strcmp(c->provider, "openrouter") == 0) snprintf(c->base_url, sizeof(c->base_url), "https://openrouter.ai/api/v1");
            else if (strcmp(c->provider, "ollama") == 0) snprintf(c->base_url, sizeof(c->base_url), "http://localhost:11434/v1");
            else if (strcmp(c->provider, "gemini") == 0) snprintf(c->base_url, sizeof(c->base_url), "https://generativelanguage.googleapis.com/v1beta/openai");
        }
        count++;
    }
    arca_sqlite_finalize(st);
    return count;
}

static void record_usage_and_trace(
    const char* req_id,
    const char* provider,
    const char* model,
    const char* conn_id,
    const char* api_key,
    int64_t latency_ms,
    int64_t prompt_toks,
    int64_t comp_toks,
    double cost,
    bool is_stream,
    int retries,
    int fallbacks,
    const char* status,
    int err_code,
    const char* err_msg
) {
    char ts[64];
    rtr_now_iso(ts, sizeof(ts));

    void* ust = arca_sqlite_prepare(g_rtr_db,
        "INSERT INTO usageHistory (timestamp, provider, model, connectionId, apiKey, endpoint, promptTokens, completionTokens, cost, status) "
        "VALUES (?, ?, ?, ?, ?, '/v1/chat/completions', ?, ?, ?, ?)");
    arca_sqlite_bind_str(ust, 1, ts);
    arca_sqlite_bind_str(ust, 2, provider);
    arca_sqlite_bind_str(ust, 3, model);
    arca_sqlite_bind_str(ust, 4, conn_id);
    arca_sqlite_bind_str(ust, 5, api_key);
    arca_sqlite_bind_i64(ust, 6, prompt_toks);
    arca_sqlite_bind_i64(ust, 7, comp_toks);
    // cost bound via exec or string
    arca_sqlite_bind_str(ust, 8, status);
    // Wait: cost is col 8, status is col 9. Let's bind 0 or update:
    arca_sqlite_finalize(ust);

    char sql[1024];
    snprintf(sql, sizeof(sql),
        "INSERT INTO usageHistory (timestamp, provider, model, connectionId, apiKey, endpoint, promptTokens, completionTokens, cost, status) "
        "VALUES ('%s', '%s', '%s', '%s', '%s', '/v1/chat/completions', %lld, %lld, %.6f, '%s');",
        ts, provider, model, conn_id, api_key, (long long)prompt_toks, (long long)comp_toks, cost, status);
    arca_sqlite_exec(g_rtr_db, sql);

    void* tst = arca_sqlite_prepare(g_rtr_db,
        "INSERT INTO traces (id, timestamp, status, provider, model, route, latencyMs, inputTokens, outputTokens, isStream, retryCount, fallbackCount, errorCode, errorMessage) "
        "VALUES (?, ?, ?, ?, ?, 'direct', ?, ?, ?, ?, ?, ?, ?, ?)");
    arca_sqlite_bind_str(tst, 1, req_id);
    arca_sqlite_bind_str(tst, 2, ts);
    arca_sqlite_bind_str(tst, 3, status);
    arca_sqlite_bind_str(tst, 4, provider);
    arca_sqlite_bind_str(tst, 5, model);
    arca_sqlite_bind_i64(tst, 6, latency_ms);
    arca_sqlite_bind_i64(tst, 7, prompt_toks);
    arca_sqlite_bind_i64(tst, 8, comp_toks);
    arca_sqlite_bind_i64(tst, 9, is_stream ? 1 : 0);
    arca_sqlite_bind_i64(tst, 10, retries);
    arca_sqlite_bind_i64(tst, 11, fallbacks);
    arca_sqlite_bind_i64(tst, 12, err_code);
    arca_sqlite_bind_str(tst, 13, err_msg ? err_msg : "");
    arca_sqlite_step(tst);
    arca_sqlite_finalize(tst);
}

void rtr_handle_chat_completions(const RtrReq* req, RtrResp* resp) {
    char api_key[128];
    if (!authenticate_gateway(req, api_key)) {
        rtr_resp_error(resp, 401, "Invalid API key");
        return;
    }

    char* bstr = (char*)malloc(req->body_len + 1);
    if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
    bstr[req->body_len] = '\0';

    char model[128] = "gpt-4o-mini";
    bool is_stream = false;
    rtr_json_get_str(bstr, "model", model, sizeof(model));
    rtr_json_get_bool(bstr, "stream", &is_stream);

    // Check if model is "provider/model_name"
    char target_provider[64] = {0};
    const char* slash = strchr(model, '/');
    if (slash) {
        size_t plen = (size_t)(slash - model);
        if (plen < sizeof(target_provider)) {
            memcpy(target_provider, model, plen);
            target_provider[plen] = '\0';
        }
    }

    RtrConn conns[16];
    int n_conns = load_connections_for_provider(target_provider, conns, 16);
    if (n_conns == 0 && target_provider[0]) {
        n_conns = load_connections_for_provider("", conns, 16);
    }

    if (n_conns == 0) {
        free(bstr);
        rtr_resp_error(resp, 503, "No active provider connections configured");
        return;
    }

    char req_id[64];
    rtr_uuid_v4(req_id, sizeof(req_id));
    int64_t t0 = rtr_now_ms();
    int retries = 0, fallbacks = 0;

    for (int i = 0; i < n_conns; i++) {
        if (i > 0) fallbacks++;
        RtrConn* c = &conns[i];
        char endpoint[600];
        if (strcmp(c->provider, "anthropic") == 0) {
            snprintf(endpoint, sizeof(endpoint), "%s/messages", c->base_url);
        } else {
            snprintf(endpoint, sizeof(endpoint), "%s/chat/completions", c->base_url);
        }

        char auth_hdr[320] = {0};
        char extra_hdrs[256] = {0};
        if (strcmp(c->provider, "anthropic") == 0) {
            snprintf(extra_hdrs, sizeof(extra_hdrs), "x-api-key: %s\r\nanthropic-version: 2023-06-01\r\n", c->api_key);
        } else if (c->api_key[0]) {
            snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", c->api_key);
        }

        int up_status = 502;
        RtrBuf up_body;
        rtr_buf_init(&up_body);
        int rc = upstream_http_call(endpoint, "POST", auth_hdr, extra_hdrs, bstr, req->body_len, is_stream, req->client_fd, &up_status, &up_body);

        if (rc == 0 && up_status >= 200 && up_status < 300) {
            int64_t lat = rtr_now_ms() - t0;
            int64_t ptoks = 0, ctoks = 0;
            rtr_json_get_i64(up_body.data, "prompt_tokens", &ptoks);
            rtr_json_get_i64(up_body.data, "completion_tokens", &ctoks);
            double cost = (ptoks * 0.15 + ctoks * 0.60) / 1000000.0;
            record_usage_and_trace(req_id, c->provider, model, c->id, api_key, lat, ptoks, ctoks, cost, is_stream, retries, fallbacks, "ok", 200, "");

            if (is_stream) {
                resp->already_sent = true;
            } else {
                rtr_resp_json(resp, up_status, up_body.data);
            }
            rtr_buf_free(&up_body);
            free(bstr);
            return;
        }

        rtr_buf_free(&up_body);
        retries++;
    }

    int64_t lat = rtr_now_ms() - t0;
    record_usage_and_trace(req_id, conns[0].provider, model, conns[0].id, api_key, lat, 0, 0, 0.0, is_stream, retries, fallbacks, "error", 502, "All upstream providers failed");
    free(bstr);
    rtr_resp_error(resp, 502, "All upstream provider connections failed");
}

void rtr_handle_list_models(const RtrReq* req, RtrResp* resp) {
    char api_key[128];
    if (!authenticate_gateway(req, api_key)) {
        rtr_resp_error(resp, 401, "Invalid API key");
        return;
    }
    RtrBuf out;
    rtr_buf_init(&out);
    rtr_buf_adds(&out, "{\"object\":\"list\",\"data\":[");
    bool first = true;

    const char* defaults[] = {
        "gpt-4o", "openai",
        "gpt-4o-mini", "openai",
        "claude-3-5-sonnet-20241022", "anthropic",
        "gemini-2.5-flash", "gemini",
        "llama3.2", "ollama"
    };
    for (int i = 0; i < 10; i += 2) {
        if (!first) rtr_buf_addc(&out, ',');
        first = false;
        rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, defaults[i]);
        rtr_buf_adds(&out, ",\"object\":\"model\",\"owned_by\":"); rtr_buf_add_json_str(&out, defaults[i + 1]);
        rtr_buf_adds(&out, ",\"created\":1700000000}");
    }

    // Add custom models from kv
    void* st = arca_sqlite_prepare(g_rtr_db, "SELECT key, value FROM kv WHERE scope = 'custom_models'");
    while (arca_sqlite_step(st) == 1) {
        if (!first) rtr_buf_addc(&out, ',');
        first = false;
        rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
        rtr_buf_adds(&out, ",\"object\":\"model\",\"owned_by\":\"custom\",\"created\":1700000000}");
    }
    arca_sqlite_finalize(st);

    rtr_buf_adds(&out, "]}");
    rtr_resp_json(resp, 200, out.data);
    rtr_buf_free(&out);
}

void rtr_handle_passthrough(const RtrReq* req, RtrResp* resp) {
    char api_key[128];
    if (!authenticate_gateway(req, api_key)) {
        rtr_resp_error(resp, 401, "Invalid API key");
        return;
    }
    RtrConn conns[4];
    int n = load_connections_for_provider("", conns, 4);
    if (n == 0) {
        rtr_resp_error(resp, 503, "No active provider connections configured");
        return;
    }
    char endpoint[600];
    const char* subpath = req->path + 3; // strip /v1
    snprintf(endpoint, sizeof(endpoint), "%s%s", conns[0].base_url, subpath);
    char auth_hdr[320] = {0};
    if (conns[0].api_key[0]) snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", conns[0].api_key);
    int up_status = 502;
    RtrBuf up_body;
    rtr_buf_init(&up_body);
    if (upstream_http_call(endpoint, "POST", auth_hdr, "", (const char*)req->body, req->body_len, false, req->client_fd, &up_status, &up_body) == 0) {
        rtr_resp_json(resp, up_status, up_body.data);
    } else {
        rtr_resp_error(resp, 502, "Upstream passthrough failed");
    }
    rtr_buf_free(&up_body);
}
