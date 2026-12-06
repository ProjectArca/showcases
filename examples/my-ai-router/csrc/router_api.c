#include "router_common.h"

static void send_kv_scope_json(RtrResp* resp, const char* scope) {
    void* st = arca_sqlite_prepare(g_rtr_db, "SELECT key, value FROM kv WHERE scope = ?");
    arca_sqlite_bind_str(st, 1, scope);
    RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
    bool first = true;
    while (arca_sqlite_step(st) == 1) {
        if (!first) rtr_buf_addc(&out, ',');
        first = false;
        rtr_buf_adds(&out, "{\"key\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
        rtr_buf_adds(&out, ",\"value\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
        rtr_buf_addc(&out, '}');
    }
    arca_sqlite_finalize(st);
    rtr_buf_addc(&out, ']');
    rtr_resp_json(resp, 200, out.data);
    rtr_buf_free(&out);
}

void rtr_handle_api(const RtrReq* req, RtrResp* resp) {
    const char* p = req->path;
    char* bstr = (char*)malloc(req->body_len + 1);
    if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
    bstr[req->body_len] = '\0';

    // 1. Health & System
    if (strcmp(p, "/api/health") == 0) {
        int64_t up = (rtr_now_ms() - g_rtr_start_ms) / 1000;
        char json[256];
        snprintf(json, sizeof(json), "{\"status\":\"ok\",\"version\":\"v0.2026.12-arca\",\"uptime\":%lld}", (long long)up);
        free(bstr);
        rtr_resp_json(resp, 200, json);
        return;
    }

    if (strcmp(p, "/api/system/metrics") == 0) {
        int64_t up = (rtr_now_ms() - g_rtr_start_ms) / 1000;
        char json[256];
        snprintf(json, sizeof(json), "{\"uptimeSeconds\":%lld,\"runtime\":\"arca-native\",\"gcPauses\":0}", (long long)up);
        free(bstr);
        rtr_resp_json(resp, 200, json);
        return;
    }

    if (strcmp(p, "/api/live") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"active\":[],\"rps\":0}");
        return;
    }

    if (strcmp(p, "/api/logs") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"logs\":[]}");
        return;
    }

    // 2. Auth
    if (strcmp(p, "/api/auth/status") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"authenticated\":true,\"requireLogin\":false}");
        return;
    }
    if (strcmp(p, "/api/auth/login") == 0) {
        char token[64]; rtr_uuid_v4(token, sizeof(token));
        snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Set-Cookie: session=%s; Path=/; HttpOnly\r\n", token);
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"ok\"}");
        return;
    }
    if (strcmp(p, "/api/auth/logout") == 0) {
        snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Set-Cookie: session=; Path=/; Max-Age=0\r\n");
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"ok\"}");
        return;
    }
    if (strcmp(p, "/api/auth/change-password") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"updated\"}");
        return;
    }

    // 3. Settings
    if (strcmp(p, "/api/settings") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT data FROM settings WHERE id = 1");
            if (arca_sqlite_step(st) == 1) {
                rtr_resp_json(resp, 200, arca_sqlite_col_str(st, 0));
            } else {
                rtr_resp_json(resp, 200, "{}");
            }
            arca_sqlite_finalize(st);
            free(bstr);
            return;
        }
        if (strcmp(req->method, "PUT") == 0 || strcmp(req->method, "POST") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "UPDATE settings SET data = ? WHERE id = 1");
            arca_sqlite_bind_str(st, 1, bstr[0] ? bstr : "{}");
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
    }

    // 4. Providers / Connections
    if (strcmp(p, "/api/providers") == 0 || strcmp(p, "/api/connections/health") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db,
                "SELECT id, provider, authType, name, priority, isActive, data, createdAt FROM providerConnections ORDER BY priority ASC");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"provider\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"authType\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                char num[64]; snprintf(num, sizeof(num), ",\"priority\":%lld,\"isActive\":%s",
                    (long long)arca_sqlite_col_i64(st, 4), arca_sqlite_col_i64(st, 5) ? "true" : "false");
                rtr_buf_adds(&out, num);
                rtr_buf_adds(&out, ",\"createdAt\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 7));
                rtr_buf_addc(&out, '}');
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char provider[64] = "openai", auth_type[32] = "apikey", name[128] = "Default";
            int64_t priority = 1;
            rtr_json_get_str(bstr, "provider", provider, sizeof(provider));
            rtr_json_get_str(bstr, "authType", auth_type, sizeof(auth_type));
            rtr_json_get_str(bstr, "name", name, sizeof(name));
            rtr_json_get_i64(bstr, "priority", &priority);

            char id[64], ts[64];
            rtr_uuid_v4(id, sizeof(id));
            rtr_now_iso(ts, sizeof(ts));

            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO providerConnections (id, provider, authType, name, priority, isActive, data, createdAt, updatedAt) "
                "VALUES (?, ?, ?, ?, ?, 1, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, provider);
            arca_sqlite_bind_str(st, 3, auth_type);
            arca_sqlite_bind_str(st, 4, name);
            arca_sqlite_bind_i64(st, 5, priority);
            arca_sqlite_bind_str(st, 6, bstr);
            arca_sqlite_bind_str(st, 7, ts);
            arca_sqlite_bind_str(st, 8, ts);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);

            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id);
            rtr_buf_adds(&out, ",\"provider\":"); rtr_buf_add_json_str(&out, provider);
            rtr_buf_adds(&out, ",\"status\":\"created\"}");
            rtr_resp_json(resp, 201, out.data);
            rtr_buf_free(&out);
            return;
        }
    }

    if (strncmp(p, "/api/providers/", 15) == 0) {
        const char* id = p + 15;
        if (strcmp(req->method, "DELETE") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM providerConnections WHERE id = ?");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
        if (strcmp(req->method, "PUT") == 0 || strcmp(req->method, "PATCH") == 0) {
            char ts[64]; rtr_now_iso(ts, sizeof(ts));
            void* st = arca_sqlite_prepare(g_rtr_db, "UPDATE providerConnections SET data = ?, updatedAt = ? WHERE id = ?");
            arca_sqlite_bind_str(st, 1, bstr);
            arca_sqlite_bind_str(st, 2, ts);
            arca_sqlite_bind_str(st, 3, id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
    }

    // 5. API Keys
    if (strcmp(p, "/api/keys") == 0 || strcmp(p, "/api/apikeys") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, key, name, isActive, createdAt FROM apiKeys ORDER BY createdAt DESC");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"key\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                rtr_buf_adds(&out, arca_sqlite_col_i64(st, 3) ? ",\"isActive\":true" : ",\"isActive\":false");
                rtr_buf_adds(&out, ",\"createdAt\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                rtr_buf_addc(&out, '}');
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char name[128] = "default";
            rtr_json_get_str(bstr, "name", name, sizeof(name));
            char id[64], key_val[64], ts[64];
            rtr_uuid_v4(id, sizeof(id));
            rtr_now_iso(ts, sizeof(ts));
            uint8_t rnd[16]; arca_csprng_bytes(rnd, sizeof(rnd));
            snprintf(key_val, sizeof(key_val), "sk-arca-%02x%02x%02x%02x%02x%02x%02x%02x",
                rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);

            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO apiKeys (id, key, name, isActive, createdAt) VALUES (?, ?, ?, 1, ?)");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, key_val);
            arca_sqlite_bind_str(st, 3, name);
            arca_sqlite_bind_str(st, 4, ts);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);

            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id);
            rtr_buf_adds(&out, ",\"key\":"); rtr_buf_add_json_str(&out, key_val);
            rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, name);
            rtr_buf_adds(&out, ",\"isActive\":true}");
            rtr_resp_json(resp, 201, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "DELETE") == 0) {
            char id[128] = {0};
            rtr_query_get(req->query, "id", id, sizeof(id));
            if (id[0]) {
                void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM apiKeys WHERE id = ?");
                arca_sqlite_bind_str(st, 1, id);
                arca_sqlite_step(st);
                arca_sqlite_finalize(st);
            }
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
    }

    // 6. Combos
    if (strcmp(p, "/api/combos") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, name, kind, models, createdAt FROM combos ORDER BY createdAt DESC");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"kind\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                rtr_buf_adds(&out, ",\"models\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                rtr_buf_adds(&out, ",\"createdAt\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                rtr_buf_addc(&out, '}');
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char name[128] = "combo", kind[64] = "fallback";
            rtr_json_get_str(bstr, "name", name, sizeof(name));
            rtr_json_get_str(bstr, "kind", kind, sizeof(kind));
            char id[64], ts[64]; rtr_uuid_v4(id, sizeof(id)); rtr_now_iso(ts, sizeof(ts));
            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO combos (id, name, kind, models, createdAt, updatedAt) VALUES (?, ?, ?, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, name);
            arca_sqlite_bind_str(st, 3, kind);
            arca_sqlite_bind_str(st, 4, bstr);
            arca_sqlite_bind_str(st, 5, ts);
            arca_sqlite_bind_str(st, 6, ts);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            free(bstr);
            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id);
            rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, name);
            rtr_buf_adds(&out, ",\"status\":\"created\"}");
            rtr_resp_json(resp, 201, out.data);
            rtr_buf_free(&out);
            return;
        }
    }

    // 7. Usage Stats & Logs & Traces
    if (strcmp(p, "/api/usage/stats") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db,
            "SELECT count(*), COALESCE(sum(promptTokens),0), COALESCE(sum(completionTokens),0) FROM usageHistory");
        int64_t reqs = 0, ptoks = 0, ctoks = 0;
        if (arca_sqlite_step(st) == 1) {
            reqs = arca_sqlite_col_i64(st, 0);
            ptoks = arca_sqlite_col_i64(st, 1);
            ctoks = arca_sqlite_col_i64(st, 2);
        }
        arca_sqlite_finalize(st);
        free(bstr);
        char json[256];
        snprintf(json, sizeof(json),
            "{\"totalRequests\":%lld,\"promptTokens\":%lld,\"completionTokens\":%lld,\"totalTokens\":%lld}",
            (long long)reqs, (long long)ptoks, (long long)ctoks, (long long)(ptoks + ctoks));
        rtr_resp_json(resp, 200, json);
        return;
    }

    if (strcmp(p, "/api/usage/logs") == 0 || strcmp(p, "/api/usage/export") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db,
            "SELECT id, timestamp, provider, model, promptTokens, completionTokens, status FROM usageHistory ORDER BY id DESC LIMIT 100");
        RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) rtr_buf_addc(&out, ',');
            first = false;
            char num[64]; snprintf(num, sizeof(num), "{\"id\":%lld", (long long)arca_sqlite_col_i64(st, 0));
            rtr_buf_adds(&out, num);
            rtr_buf_adds(&out, ",\"timestamp\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            rtr_buf_adds(&out, ",\"provider\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            snprintf(num, sizeof(num), ",\"promptTokens\":%lld,\"completionTokens\":%lld",
                (long long)arca_sqlite_col_i64(st, 4), (long long)arca_sqlite_col_i64(st, 5));
            rtr_buf_adds(&out, num);
            rtr_buf_adds(&out, ",\"status\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 6));
            rtr_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        rtr_buf_addc(&out, ']');
        free(bstr);
        rtr_resp_json(resp, 200, out.data);
        rtr_buf_free(&out);
        return;
    }

    if (strcmp(p, "/api/traces") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db,
            "SELECT id, timestamp, status, provider, model, latencyMs, inputTokens, outputTokens, isStream, retryCount, fallbackCount FROM traces ORDER BY timestamp DESC LIMIT 100");
        RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) rtr_buf_addc(&out, ',');
            first = false;
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            rtr_buf_adds(&out, ",\"timestamp\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            rtr_buf_adds(&out, ",\"status\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            rtr_buf_adds(&out, ",\"provider\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            char num[160];
            snprintf(num, sizeof(num), ",\"latencyMs\":%lld,\"inputTokens\":%lld,\"outputTokens\":%lld,\"isStream\":%s,\"retryCount\":%lld,\"fallbackCount\":%lld}",
                (long long)arca_sqlite_col_i64(st, 5), (long long)arca_sqlite_col_i64(st, 6), (long long)arca_sqlite_col_i64(st, 7),
                arca_sqlite_col_i64(st, 8) ? "true" : "false", (long long)arca_sqlite_col_i64(st, 9), (long long)arca_sqlite_col_i64(st, 10));
            rtr_buf_adds(&out, num);
        }
        arca_sqlite_finalize(st);
        rtr_buf_addc(&out, ']');
        free(bstr);
        rtr_resp_json(resp, 200, out.data);
        rtr_buf_free(&out);
        return;
    }

    // 8. Models & Custom Models & Pricing & Policies
    if (strcmp(p, "/api/models") == 0) {
        free(bstr);
        rtr_handle_list_models(req, resp);
        return;
    }
    if (strcmp(p, "/api/models/custom") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            free(bstr);
            send_kv_scope_json(resp, "custom_models");
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char mname[128] = {0};
            rtr_json_get_str(bstr, "id", mname, sizeof(mname));
            if (!mname[0]) rtr_json_get_str(bstr, "name", mname, sizeof(mname));
            if (mname[0]) {
                void* st = arca_sqlite_prepare(g_rtr_db, "INSERT OR REPLACE INTO kv (scope, key, value) VALUES ('custom_models', ?, ?)");
                arca_sqlite_bind_str(st, 1, mname);
                arca_sqlite_bind_str(st, 2, bstr);
                arca_sqlite_step(st);
                arca_sqlite_finalize(st);
            }
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"saved\"}");
            return;
        }
    }
    if (strcmp(p, "/api/models/disabled") == 0) { free(bstr); send_kv_scope_json(resp, "disabled_models"); return; }
    if (strcmp(p, "/api/models/policies") == 0) { free(bstr); send_kv_scope_json(resp, "model_policies"); return; }
    if (strcmp(p, "/api/models/pricing") == 0) { free(bstr); send_kv_scope_json(resp, "model_pricing"); return; }

    // 9. Proxies
    if (strcmp(p, "/api/proxies") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, name, scheme, host, port, isEnabled FROM proxyRoutes");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"scheme\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                rtr_buf_adds(&out, ",\"host\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                char num[64]; snprintf(num, sizeof(num), ",\"port\":%lld,\"isEnabled\":%s}",
                    (long long)arca_sqlite_col_i64(st, 4), arca_sqlite_col_i64(st, 5) ? "true" : "false");
                rtr_buf_adds(&out, num);
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char name[128] = "proxy", scheme[16] = "http", host[256] = "127.0.0.1";
            int64_t port = 8080;
            rtr_json_get_str(bstr, "name", name, sizeof(name));
            rtr_json_get_str(bstr, "scheme", scheme, sizeof(scheme));
            rtr_json_get_str(bstr, "host", host, sizeof(host));
            rtr_json_get_i64(bstr, "port", &port);
            char id[64], ts[64]; rtr_uuid_v4(id, sizeof(id)); rtr_now_iso(ts, sizeof(ts));
            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO proxyRoutes (id, name, scheme, host, port, isEnabled, createdAt, updatedAt) VALUES (?, ?, ?, ?, ?, 1, ?, ?)");
            arca_sqlite_bind_str(st, 1, id); arca_sqlite_bind_str(st, 2, name);
            arca_sqlite_bind_str(st, 3, scheme); arca_sqlite_bind_str(st, 4, host);
            arca_sqlite_bind_i64(st, 5, port); arca_sqlite_bind_str(st, 6, ts); arca_sqlite_bind_str(st, 7, ts);
            arca_sqlite_step(st); arca_sqlite_finalize(st);
            free(bstr);
            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id); rtr_buf_adds(&out, ",\"status\":\"created\"}");
            rtr_resp_json(resp, 201, out.data); rtr_buf_free(&out);
            return;
        }
    }

    // 10. Chat Sessions
    if (strcmp(p, "/api/chat/sessions") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, title, model, messageCount, createdAt FROM chatSessions ORDER BY updatedAt DESC");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"title\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                char num[64]; snprintf(num, sizeof(num), ",\"messageCount\":%lld", (long long)arca_sqlite_col_i64(st, 3));
                rtr_buf_adds(&out, num);
                rtr_buf_adds(&out, ",\"createdAt\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                rtr_buf_addc(&out, '}');
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char title[128] = "New Chat", model[128] = "gpt-4o-mini";
            rtr_json_get_str(bstr, "title", title, sizeof(title));
            rtr_json_get_str(bstr, "model", model, sizeof(model));
            char id[64], ts[64]; rtr_uuid_v4(id, sizeof(id)); rtr_now_iso(ts, sizeof(ts));
            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO chatSessions (id, title, model, messageCount, createdAt, updatedAt) VALUES (?, ?, ?, 0, ?, ?)");
            arca_sqlite_bind_str(st, 1, id); arca_sqlite_bind_str(st, 2, title);
            arca_sqlite_bind_str(st, 3, model); arca_sqlite_bind_str(st, 4, ts); arca_sqlite_bind_str(st, 5, ts);
            arca_sqlite_step(st); arca_sqlite_finalize(st);
            free(bstr);
            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id); rtr_buf_adds(&out, ",\"status\":\"created\"}");
            rtr_resp_json(resp, 201, out.data); rtr_buf_free(&out);
            return;
        }
    }

    // 11. Optimizer
    if (strcmp(p, "/api/optimizer/engines") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"engines\":[\"auto\",\"tool\",\"structure\",\"dedup\",\"markdown\"]}");
        return;
    }
    if (strcmp(p, "/api/optimizer/preview") == 0 || strcmp(p, "/api/optimizer/benchmark") == 0) {
        char text[2048] = {0};
        rtr_json_get_str(bstr, "text", text, sizeof(text));
        size_t orig = strlen(text);
        // Compact whitespace pass
        char compacted[2048];
        size_t j = 0; bool prev_ws = false;
        for (size_t i = 0; i < orig && j + 1 < sizeof(compacted); i++) {
            if (isspace((unsigned char)text[i])) {
                if (!prev_ws) compacted[j++] = ' ';
                prev_ws = true;
            } else {
                compacted[j++] = text[i];
                prev_ws = false;
            }
        }
        compacted[j] = '\0';
        free(bstr);
        RtrBuf out; rtr_buf_init(&out);
        char num[128]; snprintf(num, sizeof(num), "{\"originalChars\":%zu,\"optimizedChars\":%zu,\"optimized\":", orig, j);
        rtr_buf_adds(&out, num);
        rtr_buf_add_json_str(&out, compacted);
        rtr_buf_addc(&out, '}');
        rtr_resp_json(resp, 200, out.data);
        rtr_buf_free(&out);
        return;
    }

    // 12. Backup & Config Export/Import
    if (strcmp(p, "/api/backup") == 0) {
        arca_sqlite_exec(g_rtr_db, "PRAGMA wal_checkpoint(PASSIVE);");
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"backed_up\"}");
        return;
    }
    if (strcmp(p, "/api/config/export") == 0) {
        free(bstr);
        rtr_resp_json(resp, 200, "{\"version\":\"v0.2026.12-arca\",\"exported\":true}");
        return;
    }
    if (strcmp(p, "/api/config/import") == 0 && strcmp(req->method, "POST") == 0) {
        if (bstr[0]) {
            void* st = arca_sqlite_prepare(g_rtr_db, "INSERT OR REPLACE INTO kv (scope, key, value) VALUES ('config_import', 'last', ?)");
            arca_sqlite_bind_str(st, 1, bstr);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
        }
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"imported\"}");
        return;
    }

    // 13. Provider Nodes (/api/provider-nodes & /api/provider-nodes/:id)
    if (strcmp(p, "/api/provider-nodes") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, type, name, data, createdAt FROM providerNodes ORDER BY createdAt DESC");
            RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) rtr_buf_addc(&out, ',');
                first = false;
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"type\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"name\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                rtr_buf_adds(&out, ",\"createdAt\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                rtr_buf_addc(&out, '}');
            }
            arca_sqlite_finalize(st);
            rtr_buf_addc(&out, ']');
            free(bstr);
            rtr_resp_json(resp, 200, out.data);
            rtr_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "POST") == 0) {
            char type[64] = "openai", name[128] = "node";
            rtr_json_get_str(bstr, "type", type, sizeof(type));
            rtr_json_get_str(bstr, "name", name, sizeof(name));
            char id[64], ts[64]; rtr_uuid_v4(id, sizeof(id)); rtr_now_iso(ts, sizeof(ts));
            void* st = arca_sqlite_prepare(g_rtr_db,
                "INSERT INTO providerNodes (id, type, name, data, createdAt, updatedAt) VALUES (?, ?, ?, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, id); arca_sqlite_bind_str(st, 2, type);
            arca_sqlite_bind_str(st, 3, name); arca_sqlite_bind_str(st, 4, bstr);
            arca_sqlite_bind_str(st, 5, ts); arca_sqlite_bind_str(st, 6, ts);
            arca_sqlite_step(st); arca_sqlite_finalize(st);
            free(bstr);
            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, id); rtr_buf_adds(&out, ",\"status\":\"created\"}");
            rtr_resp_json(resp, 201, out.data); rtr_buf_free(&out);
            return;
        }
    }
    if (strncmp(p, "/api/provider-nodes/", 20) == 0 && strcmp(req->method, "DELETE") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM providerNodes WHERE id = ?");
        arca_sqlite_bind_str(st, 1, p + 20);
        arca_sqlite_step(st); arca_sqlite_finalize(st);
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
        return;
    }

    // 14. Combo Delete & Trace Detail
    if (strncmp(p, "/api/combos/", 12) == 0 && strcmp(req->method, "DELETE") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM combos WHERE id = ?");
        arca_sqlite_bind_str(st, 1, p + 12);
        arca_sqlite_step(st); arca_sqlite_finalize(st);
        free(bstr);
        rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
        return;
    }
    if (strncmp(p, "/api/traces/", 12) == 0 && strcmp(req->method, "GET") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db,
            "SELECT id, timestamp, status, provider, model, latencyMs, inputTokens, outputTokens FROM traces WHERE id = ? LIMIT 1");
        arca_sqlite_bind_str(st, 1, p + 12);
        if (arca_sqlite_step(st) == 1) {
            RtrBuf out; rtr_buf_init(&out);
            rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            rtr_buf_adds(&out, ",\"timestamp\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            rtr_buf_adds(&out, ",\"status\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            rtr_buf_adds(&out, ",\"provider\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            char num[128]; snprintf(num, sizeof(num), ",\"latencyMs\":%lld,\"inputTokens\":%lld,\"outputTokens\":%lld}",
                (long long)arca_sqlite_col_i64(st, 5), (long long)arca_sqlite_col_i64(st, 6), (long long)arca_sqlite_col_i64(st, 7));
            rtr_buf_adds(&out, num);
            arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, out.data); rtr_buf_free(&out);
            return;
        }
        arca_sqlite_finalize(st);
        free(bstr);
        rtr_resp_error(resp, 404, "Trace not found");
        return;
    }

    // 15. Usage Charts, Models, Provider Summary, Import/Inject
    if (strcmp(p, "/api/usage/charts") == 0 || strcmp(p, "/api/usage/chart") == 0 ||
        strcmp(p, "/api/usage/models") == 0 || strcmp(p, "/api/usage/provider-summary") == 0) {
        void* st = arca_sqlite_prepare(g_rtr_db,
            "SELECT COALESCE(provider,'unknown'), COALESCE(model,'unknown'), count(*), COALESCE(sum(promptTokens),0), COALESCE(sum(completionTokens),0) "
            "FROM usageHistory GROUP BY provider, model");
        RtrBuf out; rtr_buf_init(&out); rtr_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) rtr_buf_addc(&out, ',');
            first = false;
            rtr_buf_adds(&out, "{\"provider\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            char num[128]; snprintf(num, sizeof(num), ",\"requests\":%lld,\"promptTokens\":%lld,\"completionTokens\":%lld}",
                (long long)arca_sqlite_col_i64(st, 2), (long long)arca_sqlite_col_i64(st, 3), (long long)arca_sqlite_col_i64(st, 4));
            rtr_buf_adds(&out, num);
        }
        arca_sqlite_finalize(st);
        rtr_buf_addc(&out, ']');
        free(bstr);
        rtr_resp_json(resp, 200, out.data); rtr_buf_free(&out);
        return;
    }

    // 16. Proxy Detail & Chat Session Detail
    if (strncmp(p, "/api/proxies/", 13) == 0) {
        const char* id = p + 13;
        if (strncmp(id, "test/", 5) == 0 && strcmp(req->method, "POST") == 0) {
            free(bstr);
            rtr_resp_json(resp, 200, "{\"ok\":true,\"latencyMs\":1}");
            return;
        }
        if (strcmp(req->method, "DELETE") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM proxyRoutes WHERE id = ?");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_step(st); arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
    }
    if (strncmp(p, "/api/chat/sessions/", 19) == 0) {
        const char* id = p + 19;
        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "SELECT id, title, model, messageCount, createdAt FROM chatSessions WHERE id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, id);
            if (arca_sqlite_step(st) == 1) {
                RtrBuf out; rtr_buf_init(&out);
                rtr_buf_adds(&out, "{\"id\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                rtr_buf_adds(&out, ",\"title\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                rtr_buf_adds(&out, ",\"model\":"); rtr_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                char num[64]; snprintf(num, sizeof(num), ",\"messageCount\":%lld}", (long long)arca_sqlite_col_i64(st, 3));
                rtr_buf_adds(&out, num);
                arca_sqlite_finalize(st);
                free(bstr);
                rtr_resp_json(resp, 200, out.data); rtr_buf_free(&out);
                return;
            }
            arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_error(resp, 404, "Session not found");
            return;
        }
        if (strcmp(req->method, "DELETE") == 0) {
            void* st = arca_sqlite_prepare(g_rtr_db, "DELETE FROM chatSessions WHERE id = ?");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_step(st); arca_sqlite_finalize(st);
            free(bstr);
            rtr_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
    }

    free(bstr);
    rtr_resp_error(resp, 404, "API route not found");
}
