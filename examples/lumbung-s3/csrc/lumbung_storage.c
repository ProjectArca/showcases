#include "lumbung_common.h"

static int write_blob_file(const char* hash, const uint8_t* data, size_t len) {
    char path[700];
    snprintf(path, sizeof(path), "%s/blobs/%s", g_lbg_storage_dir, hash);
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    if (len > 0 && data) {
        size_t written = fwrite(data, 1, len, f);
        if (written != len) { fclose(f); return -1; }
    }
    fclose(f);
    return 0;
}

static uint8_t* read_blob_file(const char* hash, size_t* out_len) {
    char path[700];
    snprintf(path, sizeof(path), "%s/blobs/%s", g_lbg_storage_dir, hash);
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = (sz > 0) ? fread(buf, 1, (size_t)sz, f) : 0;
    buf[rd] = '\0';
    fclose(f);
    *out_len = rd;
    return buf;
}

static void delete_blob_file(const char* hash) {
    char path[700];
    snprintf(path, sizeof(path), "%s/blobs/%s", g_lbg_storage_dir, hash);
    unlink(path);
}

static const char* detect_mime(const char* key, const char* stored_ct) {
    if (stored_ct && stored_ct[0] && strcmp(stored_ct, "application/octet-stream") != 0) {
        return stored_ct;
    }
    const char* ext = strrchr(key, '.');
    if (ext) {
        if (strcasecmp(ext, ".png") == 0) return "image/png";
        if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) return "image/jpeg";
        if (strcasecmp(ext, ".gif") == 0) return "image/gif";
        if (strcasecmp(ext, ".webp") == 0) return "image/webp";
        if (strcasecmp(ext, ".svg") == 0) return "image/svg+xml";
        if (strcasecmp(ext, ".mp4") == 0) return "video/mp4";
        if (strcasecmp(ext, ".webm") == 0) return "video/webm";
        if (strcasecmp(ext, ".mp3") == 0) return "audio/mpeg";
        if (strcasecmp(ext, ".wav") == 0) return "audio/wav";
        if (strcasecmp(ext, ".pdf") == 0) return "application/pdf";
        if (strcasecmp(ext, ".txt") == 0) return "text/plain";
        if (strcasecmp(ext, ".json") == 0) return "application/json";
    }
    return stored_ct && stored_ct[0] ? stored_ct : "application/octet-stream";
}

// === METRICS ===
void lbg_handle_metrics(const LbgReq* req, LbgResp* resp) {
    LbgUser u;
    if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }

    int64_t bucket_count = 0, object_count = 0, total_size = 0;
    if (u.user_id[0] == '\0') {
        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT count(*) FROM buckets");
        if (arca_sqlite_step(st) == 1) bucket_count = arca_sqlite_col_i64(st, 0);
        arca_sqlite_finalize(st);

        st = arca_sqlite_prepare(g_lbg_db, "SELECT count(*), COALESCE(sum(size), 0) FROM objects");
        if (arca_sqlite_step(st) == 1) {
            object_count = arca_sqlite_col_i64(st, 0);
            total_size = arca_sqlite_col_i64(st, 1);
        }
        arca_sqlite_finalize(st);
    } else {
        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT count(*) FROM buckets WHERE user_id = ?");
        arca_sqlite_bind_str(st, 1, u.user_id);
        if (arca_sqlite_step(st) == 1) bucket_count = arca_sqlite_col_i64(st, 0);
        arca_sqlite_finalize(st);

        st = arca_sqlite_prepare(g_lbg_db,
            "SELECT count(o.id), COALESCE(sum(o.size), 0) FROM objects o INNER JOIN buckets b ON o.bucket_id = b.id WHERE b.user_id = ?");
        arca_sqlite_bind_str(st, 1, u.user_id);
        if (arca_sqlite_step(st) == 1) {
            object_count = arca_sqlite_col_i64(st, 0);
            total_size = arca_sqlite_col_i64(st, 1);
        }
        arca_sqlite_finalize(st);
    }

    double gb = (double)total_size / (1024.0 * 1024.0 * 1024.0);
    double mb = (double)total_size / (1024.0 * 1024.0);
    double used_pct = (gb / 100.0) * 100.0;
    if (used_pct > 100.0) used_pct = 100.0;

    char disp[64];
    if (total_size < (1024LL * 1024LL * 1024LL)) snprintf(disp, sizeof(disp), "%.2f MB", mb);
    else snprintf(disp, sizeof(disp), "%.2f GB", gb);

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t now_ms = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
    int64_t secs = (now_ms - g_lbg_start_ms) / 1000LL;
    if (secs < 0) secs = 0;

    char json[512];
    snprintf(json, sizeof(json),
        "{\"totalStorage\":\"%s\",\"usedPercentage\":%.2f,\"bucketCount\":%lld,\"objectCount\":%lld,\"totalBytes\":%lld,\"uptime\":\"%llds\"}",
        disp, used_pct, (long long)bucket_count, (long long)object_count, (long long)total_size, (long long)secs);
    lbg_resp_json(resp, 200, json);
}

// === BUCKETS ===
void lbg_handle_buckets(const LbgReq* req, LbgResp* resp) {
    LbgUser u;
    if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }

    const char* sub = req->path + strlen("/api/buckets");
    if (strcmp(req->method, "GET") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        void* st = NULL;
        if (u.user_id[0] == '\0') {
            st = arca_sqlite_prepare(g_lbg_db, "SELECT id, name, user_id, created_at, visibility, versioning FROM buckets ORDER BY created_at DESC");
        } else {
            st = arca_sqlite_prepare(g_lbg_db, "SELECT id, name, user_id, created_at, visibility, versioning FROM buckets WHERE user_id = ? ORDER BY created_at DESC");
            arca_sqlite_bind_str(st, 1, u.user_id);
        }
        LbgBuf out;
        lbg_buf_init(&out);
        lbg_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            lbg_buf_adds(&out, ",\"name\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            lbg_buf_adds(&out, ",\"userId\":");
            if (arca_sqlite_col_is_null(st, 2)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            lbg_buf_adds(&out, ",\"visibility\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            lbg_buf_adds(&out, ",\"versioning\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 5));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_addc(&out, ']');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        char* bstr = (char*)malloc(req->body_len + 1);
        if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
        bstr[req->body_len] = '\0';
        char name[128] = {0}, vis[32] = "private", ver[32] = "disabled";
        lbg_json_get_str(bstr, "name", name, sizeof(name));
        lbg_json_get_str(bstr, "visibility", vis, sizeof(vis));
        lbg_json_get_str(bstr, "versioning", ver, sizeof(ver));
        free(bstr);

        if (!name[0]) { lbg_resp_error(resp, 400, "Name is required"); return; }
        if (strcmp(vis, "public") != 0) snprintf(vis, sizeof(vis), "private");
        if (strcmp(ver, "enabled") != 0 && strcmp(ver, "suspended") != 0) snprintf(ver, sizeof(ver), "disabled");

        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id FROM buckets WHERE name = ? LIMIT 1");
        arca_sqlite_bind_str(st, 1, name);
        int rc = arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        if (rc == 1) { lbg_resp_error(resp, 409, "Bucket name already exists"); return; }

        char id[64];
        lbg_uuid_v4(id, sizeof(id));
        if (u.user_id[0]) {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO buckets (id, name, user_id, visibility, versioning) VALUES (?, ?, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, name);
            arca_sqlite_bind_str(st, 3, u.user_id);
            arca_sqlite_bind_str(st, 4, vis);
            arca_sqlite_bind_str(st, 5, ver);
        } else {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO buckets (id, name, user_id, visibility, versioning) VALUES (?, ?, NULL, ?, ?)");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, name);
            arca_sqlite_bind_str(st, 3, vis);
            arca_sqlite_bind_str(st, 4, ver);
        }
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);

        LbgBuf out;
        lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, id);
        lbg_buf_adds(&out, ",\"name\":"); lbg_buf_add_json_str(&out, name);
        lbg_buf_adds(&out, ",\"visibility\":"); lbg_buf_add_json_str(&out, vis);
        lbg_buf_adds(&out, ",\"versioning\":"); lbg_buf_add_json_str(&out, ver);
        lbg_buf_adds(&out, ",\"status\":\"created\"}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (sub[0] == '/' && sub[1] != '\0') {
        const char* id_start = sub + 1;
        const char* slash = strchr(id_start, '/');
        char bucket_id[128];
        if (slash) {
            size_t len = (size_t)(slash - id_start);
            if (len >= sizeof(bucket_id)) len = sizeof(bucket_id) - 1;
            memcpy(bucket_id, id_start, len);
            bucket_id[len] = '\0';
        } else {
            snprintf(bucket_id, sizeof(bucket_id), "%s", id_start);
        }

        // Ownership check if non-admin user
        if (u.user_id[0]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT user_id FROM buckets WHERE id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, bucket_id);
            int rc = arca_sqlite_step(st);
            bool owned = (rc == 1 && !arca_sqlite_col_is_null(st, 0) && strcmp(arca_sqlite_col_str(st, 0), u.user_id) == 0);
            arca_sqlite_finalize(st);
            if (!owned) { lbg_resp_error(resp, 403, "Forbidden: You do not own this bucket"); return; }
        }

        if (strcmp(req->method, "DELETE") == 0 && !slash) {
            void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM buckets WHERE id = ?");
            arca_sqlite_bind_str(st, 1, bucket_id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }

        if (strcmp(req->method, "PATCH") == 0 && slash && strcmp(slash, "/visibility") == 0) {
            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            char vis[32] = {0};
            lbg_json_get_str(bstr, "visibility", vis, sizeof(vis));
            free(bstr);
            if (strcmp(vis, "public") != 0 && strcmp(vis, "private") != 0) {
                lbg_resp_error(resp, 400, "Invalid visibility");
                return;
            }
            void* st = arca_sqlite_prepare(g_lbg_db, "UPDATE buckets SET visibility = ? WHERE id = ?");
            arca_sqlite_bind_str(st, 1, vis);
            arca_sqlite_bind_str(st, 2, bucket_id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }

        if (strcmp(req->method, "PATCH") == 0 && slash && strcmp(slash, "/versioning") == 0) {
            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            char ver[32] = {0};
            lbg_json_get_str(bstr, "versioning", ver, sizeof(ver));
            free(bstr);
            if (strcmp(ver, "enabled") != 0 && strcmp(ver, "disabled") != 0 && strcmp(ver, "suspended") != 0) {
                lbg_resp_error(resp, 400, "Invalid versioning");
                return;
            }
            void* st = arca_sqlite_prepare(g_lbg_db, "UPDATE buckets SET versioning = ? WHERE id = ?");
            arca_sqlite_bind_str(st, 1, ver);
            arca_sqlite_bind_str(st, 2, bucket_id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
    }

    lbg_resp_error(resp, 404, "Bucket route not found");
}

// === KEYS & CORS ===
void lbg_handle_keys(const LbgReq* req, LbgResp* resp) {
    LbgUser u;
    if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }

    const char* sub = req->path + strlen("/api/keys");

    // CORS routes
    if (strncmp(sub, "/cors", 5) == 0) {
        const char* csub = sub + 5;
        if (strcmp(req->method, "GET") == 0 && (csub[0] == '\0' || strcmp(csub, "/") == 0)) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, bucket_id, allowed_origins, allowed_methods, allowed_headers, max_age, created_at FROM cors_rules");
            LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '[');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) lbg_buf_addc(&out, ',');
                first = false;
                lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                lbg_buf_adds(&out, ",\"bucketId\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                lbg_buf_adds(&out, ",\"allowedOrigins\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                lbg_buf_adds(&out, ",\"allowedMethods\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                lbg_buf_adds(&out, ",\"allowedHeaders\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                char num[32]; snprintf(num, sizeof(num), ",\"maxAge\":%lld}", (long long)arca_sqlite_col_i64(st, 5));
                lbg_buf_adds(&out, num);
            }
            arca_sqlite_finalize(st);
            lbg_buf_addc(&out, ']');
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "GET") == 0 && strncmp(csub, "/bucket/", 8) == 0) {
            const char* bid = csub + 8;
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, bucket_id, allowed_origins, allowed_methods, allowed_headers, max_age FROM cors_rules WHERE bucket_id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, bid);
            if (arca_sqlite_step(st) == 1) {
                LbgBuf out; lbg_buf_init(&out);
                lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                lbg_buf_adds(&out, ",\"bucketId\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                lbg_buf_adds(&out, ",\"allowedOrigins\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                lbg_buf_adds(&out, ",\"allowedMethods\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                lbg_buf_adds(&out, ",\"allowedHeaders\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                char num[32]; snprintf(num, sizeof(num), ",\"maxAge\":%lld}", (long long)arca_sqlite_col_i64(st, 5));
                lbg_buf_adds(&out, num);
                arca_sqlite_finalize(st);
                lbg_resp_json(resp, 200, out.data);
                lbg_buf_free(&out);
                return;
            }
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "null");
            return;
        }
        if (strcmp(req->method, "POST") == 0 && (csub[0] == '\0' || strcmp(csub, "/") == 0)) {
            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            char bid[128] = {0}, origins[256] = {0}, methods[256] = {0}, headers[256] = "*";
            int64_t max_age = 3600;
            lbg_json_get_str(bstr, "bucketId", bid, sizeof(bid));
            lbg_json_get_str(bstr, "allowedOrigins", origins, sizeof(origins));
            lbg_json_get_str(bstr, "allowedMethods", methods, sizeof(methods));
            lbg_json_get_str(bstr, "allowedHeaders", headers, sizeof(headers));
            lbg_json_get_i64(bstr, "maxAge", &max_age);
            free(bstr);
            if (!bid[0] || !origins[0] || !methods[0]) { lbg_resp_error(resp, 400, "Missing required fields"); return; }

            char id[64];
            lbg_uuid_v4(id, sizeof(id));
            void* st = arca_sqlite_prepare(g_lbg_db,
                "INSERT INTO cors_rules (id, bucket_id, allowed_origins, allowed_methods, allowed_headers, max_age) "
                "VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(bucket_id) DO UPDATE SET "
                "allowed_origins=excluded.allowed_origins, allowed_methods=excluded.allowed_methods, "
                "allowed_headers=excluded.allowed_headers, max_age=excluded.max_age");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, bid);
            arca_sqlite_bind_str(st, 3, origins);
            arca_sqlite_bind_str(st, 4, methods);
            arca_sqlite_bind_str(st, 5, headers);
            arca_sqlite_bind_i64(st, 6, max_age);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"saved\"}");
            return;
        }
        if (strcmp(req->method, "DELETE") == 0 && csub[0] == '/' && csub[1]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM cors_rules WHERE id = ?");
            arca_sqlite_bind_str(st, 1, csub + 1);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
    }

    // Access keys CRUD
    if (strcmp(req->method, "GET") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        void* st = NULL;
        if (u.user_id[0] == '\0') {
            st = arca_sqlite_prepare(g_lbg_db, "SELECT id, access_key, status, created_at FROM access_keys ORDER BY created_at DESC");
        } else {
            st = arca_sqlite_prepare(g_lbg_db, "SELECT id, access_key, status, created_at FROM access_keys WHERE user_id = ? ORDER BY created_at DESC");
            arca_sqlite_bind_str(st, 1, u.user_id);
        }
        LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            lbg_buf_adds(&out, ",\"accessKey\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            lbg_buf_adds(&out, ",\"status\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_addc(&out, ']');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        char id[64];
        lbg_uuid_v4(id, sizeof(id));
        uint8_t rnd[32];
        arca_csprng_bytes(rnd, sizeof(rnd));
        char ak[32], sk[65];
        static const char hex[] = "0123456789abcdef";
        static const char HEX[] = "0123456789ABCDEF";
        strcpy(ak, "LBG");
        for (int i = 0; i < 8; i++) {
            ak[3 + i * 2] = HEX[(rnd[i] >> 4) & 0xf];
            ak[3 + i * 2 + 1] = HEX[rnd[i] & 0xf];
        }
        ak[19] = '\0';
        for (int i = 0; i < 32; i++) {
            sk[i * 2] = hex[(rnd[i] >> 4) & 0xf];
            sk[i * 2 + 1] = hex[rnd[i] & 0xf];
        }
        sk[64] = '\0';

        void* st = NULL;
        if (u.user_id[0]) {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO access_keys (id, user_id, access_key, secret_key, status) VALUES (?, ?, ?, ?, 'active')");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, u.user_id);
            arca_sqlite_bind_str(st, 3, ak);
            arca_sqlite_bind_str(st, 4, sk);
        } else {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO access_keys (id, user_id, access_key, secret_key, status) VALUES (?, NULL, ?, ?, 'active')");
            arca_sqlite_bind_str(st, 1, id);
            arca_sqlite_bind_str(st, 2, ak);
            arca_sqlite_bind_str(st, 3, sk);
        }
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);

        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, id);
        lbg_buf_adds(&out, ",\"accessKey\":"); lbg_buf_add_json_str(&out, ak);
        lbg_buf_adds(&out, ",\"secretKey\":"); lbg_buf_add_json_str(&out, sk);
        lbg_buf_adds(&out, ",\"status\":\"active\"}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "DELETE") == 0 && sub[0] == '/' && sub[1]) {
        const char* id = sub + 1;
        if (u.user_id[0]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT user_id FROM access_keys WHERE id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, id);
            int rc = arca_sqlite_step(st);
            bool owned = (rc == 1 && !arca_sqlite_col_is_null(st, 0) && strcmp(arca_sqlite_col_str(st, 0), u.user_id) == 0);
            arca_sqlite_finalize(st);
            if (!owned) { lbg_resp_error(resp, 403, "Forbidden"); return; }
        }
        void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM access_keys WHERE id = ?");
        arca_sqlite_bind_str(st, 1, id);
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
        return;
    }

    lbg_resp_error(resp, 404, "Key route not found");
}

// === SHARES ===
void lbg_handle_shares(const LbgReq* req, LbgResp* resp) {
    const char* sub = req->path + strlen("/api/shares");

    // Public share lookup (NO auth)
    if (strcmp(req->method, "GET") == 0 && strncmp(sub, "/public/", 8) == 0) {
        const char* sid = sub + 8;
        void* st = arca_sqlite_prepare(g_lbg_db,
            "SELECT s.id, s.bucket_name, s.key, s.created_at, s.expires_at, o.size, o.content_type "
            "FROM shares s INNER JOIN objects o ON s.object_id = o.id WHERE s.id = ? LIMIT 1");
        arca_sqlite_bind_str(st, 1, sid);
        if (arca_sqlite_step(st) != 1) {
            arca_sqlite_finalize(st);
            lbg_resp_error(resp, 404, "Share not found");
            return;
        }
        char bname[128], key[512], created[64], expires[64], ct[128];
        snprintf(bname, sizeof(bname), "%s", arca_sqlite_col_str(st, 1));
        snprintf(key, sizeof(key), "%s", arca_sqlite_col_str(st, 2));
        snprintf(created, sizeof(created), "%s", arca_sqlite_col_str(st, 3));
        if (arca_sqlite_col_is_null(st, 4)) expires[0] = '\0';
        else snprintf(expires, sizeof(expires), "%s", arca_sqlite_col_str(st, 4));
        int64_t sz = arca_sqlite_col_i64(st, 5);
        snprintf(ct, sizeof(ct), "%s", arca_sqlite_col_is_null(st, 6) ? "application/octet-stream" : arca_sqlite_col_str(st, 6));
        arca_sqlite_finalize(st);

        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        int64_t exp_ms = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL + 3600000LL;
        char sig[65];
        lbg_sign_presigned_url(bname, key, exp_ms, sig);

        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, sid);
        lbg_buf_adds(&out, ",\"bucketName\":"); lbg_buf_add_json_str(&out, bname);
        lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, key);
        lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, created);
        lbg_buf_adds(&out, ",\"expiresAt\":"); if (expires[0]) lbg_buf_add_json_str(&out, expires); else lbg_buf_adds(&out, "null");
        char num[128]; snprintf(num, sizeof(num), ",\"size\":%lld", (long long)sz);
        lbg_buf_adds(&out, num);
        lbg_buf_adds(&out, ",\"contentType\":"); lbg_buf_add_json_str(&out, ct);
        char dl_url[1024];
        snprintf(dl_url, sizeof(dl_url), "/objects/%s/%s?expires=%lld&signature=%s", bname, key, (long long)exp_ms, sig);
        lbg_buf_adds(&out, ",\"downloadUrl\":"); lbg_buf_add_json_str(&out, dl_url);
        lbg_buf_addc(&out, '}');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    LbgUser u;
    if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }

    if (strcmp(req->method, "POST") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        char* bstr = (char*)malloc(req->body_len + 1);
        if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
        bstr[req->body_len] = '\0';
        char bname[128] = {0}, key[512] = {0}, exp[64] = {0};
        lbg_json_get_str(bstr, "bucketName", bname, sizeof(bname));
        lbg_json_get_str(bstr, "key", key, sizeof(key));
        lbg_json_get_str(bstr, "expiresAt", exp, sizeof(exp));
        free(bstr);
        if (!bname[0] || !key[0]) { lbg_resp_error(resp, 400, "Bucket name and key are required"); return; }

        void* st = arca_sqlite_prepare(g_lbg_db,
            "SELECT o.id FROM objects o INNER JOIN buckets b ON o.bucket_id = b.id "
            "WHERE b.name = ? AND o.key = ? AND o.is_latest = 1 LIMIT 1");
        arca_sqlite_bind_str(st, 1, bname);
        arca_sqlite_bind_str(st, 2, key);
        if (arca_sqlite_step(st) != 1) {
            arca_sqlite_finalize(st);
            lbg_resp_error(resp, 404, "Object not found");
            return;
        }
        char oid[64];
        snprintf(oid, sizeof(oid), "%s", arca_sqlite_col_str(st, 0));
        arca_sqlite_finalize(st);

        char sid[64];
        lbg_uuid_v4(sid, sizeof(sid));
        if (exp[0]) {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO shares (id, object_id, bucket_name, key, expires_at) VALUES (?, ?, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, sid);
            arca_sqlite_bind_str(st, 2, oid);
            arca_sqlite_bind_str(st, 3, bname);
            arca_sqlite_bind_str(st, 4, key);
            arca_sqlite_bind_str(st, 5, exp);
        } else {
            st = arca_sqlite_prepare(g_lbg_db, "INSERT INTO shares (id, object_id, bucket_name, key, expires_at) VALUES (?, ?, ?, ?, NULL)");
            arca_sqlite_bind_str(st, 1, sid);
            arca_sqlite_bind_str(st, 2, oid);
            arca_sqlite_bind_str(st, 3, bname);
            arca_sqlite_bind_str(st, 4, key);
        }
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);

        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, sid);
        lbg_buf_adds(&out, ",\"bucketName\":"); lbg_buf_add_json_str(&out, bname);
        lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, key);
        lbg_buf_adds(&out, ",\"status\":\"created\"}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && (sub[0] == '\0' || strcmp(sub, "/") == 0)) {
        void* st = arca_sqlite_prepare(g_lbg_db,
            "SELECT s.id, s.bucket_name, s.key, s.created_at, s.expires_at, o.size, o.content_type "
            "FROM shares s INNER JOIN objects o ON s.object_id = o.id ORDER BY s.created_at DESC");
        LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            lbg_buf_adds(&out, ",\"bucketName\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            lbg_buf_adds(&out, ",\"expiresAt\":");
            if (arca_sqlite_col_is_null(st, 4)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            char num[64]; snprintf(num, sizeof(num), ",\"size\":%lld", (long long)arca_sqlite_col_i64(st, 5));
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"contentType\":");
            if (arca_sqlite_col_is_null(st, 6)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 6));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_addc(&out, ']');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "DELETE") == 0 && sub[0] == '/' && sub[1]) {
        void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM shares WHERE id = ?");
        arca_sqlite_bind_str(st, 1, sub + 1);
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        lbg_resp_json(resp, 200, "{\"status\":\"revoked\"}");
        return;
    }

    lbg_resp_error(resp, 404, "Share route not found");
}

// === LIFECYCLE ===
void lbg_handle_lifecycle(const LbgReq* req, LbgResp* resp) {
    LbgUser u;
    if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }

    const char* sub = req->path + strlen("/api/lifecycle");

    if (strcmp(req->method, "POST") == 0 && strcmp(sub, "/evaluate") == 0) {
        void* st = arca_sqlite_prepare(g_lbg_db,
            "SELECT id, bucket_id, prefix, expiration_days FROM lifecycle_rules WHERE status = 'enabled'");
        int actions = 0;
        while (arca_sqlite_step(st) == 1) {
            const char* bid = arca_sqlite_col_str(st, 1);
            const char* prefix = arca_sqlite_col_is_null(st, 2) ? "" : arca_sqlite_col_str(st, 2);
            int64_t exp_days = arca_sqlite_col_is_null(st, 3) ? 0 : arca_sqlite_col_i64(st, 3);
            if (exp_days > 0) {
                char sql[512];
                snprintf(sql, sizeof(sql),
                    "SELECT id, key, hash FROM objects WHERE bucket_id = ? AND created_at < datetime('now', '-%lld days')",
                    (long long)exp_days);
                void* ost = arca_sqlite_prepare(g_lbg_db, sql);
                arca_sqlite_bind_str(ost, 1, bid);
                while (arca_sqlite_step(ost) == 1) {
                    const char* oid = arca_sqlite_col_str(ost, 0);
                    const char* okey = arca_sqlite_col_str(ost, 1);
                    const char* ohash = arca_sqlite_col_str(ost, 2);
                    if (!prefix[0] || strncmp(okey, prefix, strlen(prefix)) == 0) {
                        delete_blob_file(ohash);
                        void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM objects WHERE id = ?");
                        arca_sqlite_bind_str(dst, 1, oid);
                        arca_sqlite_step(dst);
                        arca_sqlite_finalize(dst);
                        actions++;
                    }
                }
                arca_sqlite_finalize(ost);
            }
        }
        arca_sqlite_finalize(st);
        char json[128];
        snprintf(json, sizeof(json), "{\"status\":\"evaluated\",\"actions\":%d}", actions);
        lbg_resp_json(resp, 200, json);
        return;
    }

    if (sub[0] == '/' && sub[1]) {
        const char* bid_start = sub + 1;
        const char* slash = strchr(bid_start, '/');
        if (!slash) {
            if (strcmp(req->method, "GET") == 0) {
                void* st = arca_sqlite_prepare(g_lbg_db,
                    "SELECT id, bucket_id, name, prefix, status, expiration_days, noncurrent_expiration_days, created_at "
                    "FROM lifecycle_rules WHERE bucket_id = ? ORDER BY created_at DESC");
                arca_sqlite_bind_str(st, 1, bid_start);
                LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '[');
                bool first = true;
                while (arca_sqlite_step(st) == 1) {
                    if (!first) lbg_buf_addc(&out, ',');
                    first = false;
                    lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                    lbg_buf_adds(&out, ",\"bucketId\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
                    lbg_buf_adds(&out, ",\"name\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
                    lbg_buf_adds(&out, ",\"prefix\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
                    lbg_buf_adds(&out, ",\"status\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
                    char num[128];
                    if (arca_sqlite_col_is_null(st, 5)) lbg_buf_adds(&out, ",\"expirationDays\":null");
                    else { snprintf(num, sizeof(num), ",\"expirationDays\":%lld", (long long)arca_sqlite_col_i64(st, 5)); lbg_buf_adds(&out, num); }
                    if (arca_sqlite_col_is_null(st, 6)) lbg_buf_adds(&out, ",\"noncurrentExpirationDays\":null");
                    else { snprintf(num, sizeof(num), ",\"noncurrentExpirationDays\":%lld", (long long)arca_sqlite_col_i64(st, 6)); lbg_buf_adds(&out, num); }
                    lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 7));
                    lbg_buf_addc(&out, '}');
                }
                arca_sqlite_finalize(st);
                lbg_buf_addc(&out, ']');
                lbg_resp_json(resp, 200, out.data);
                lbg_buf_free(&out);
                return;
            }
            if (strcmp(req->method, "POST") == 0) {
                char* bstr = (char*)malloc(req->body_len + 1);
                if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
                bstr[req->body_len] = '\0';
                char name[128] = "Untitled Rule", prefix[256] = "", status[32] = "enabled";
                int64_t exp_days = 0, noncurr_days = 0;
                bool has_exp = lbg_json_get_i64(bstr, "expirationDays", &exp_days);
                bool has_non = lbg_json_get_i64(bstr, "noncurrentExpirationDays", &noncurr_days);
                lbg_json_get_str(bstr, "name", name, sizeof(name));
                lbg_json_get_str(bstr, "prefix", prefix, sizeof(prefix));
                lbg_json_get_str(bstr, "status", status, sizeof(status));
                free(bstr);

                char rid[64];
                lbg_uuid_v4(rid, sizeof(rid));
                void* st = arca_sqlite_prepare(g_lbg_db,
                    "INSERT INTO lifecycle_rules (id, bucket_id, name, prefix, status, expiration_days, noncurrent_expiration_days) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?)");
                arca_sqlite_bind_str(st, 1, rid);
                arca_sqlite_bind_str(st, 2, bid_start);
                arca_sqlite_bind_str(st, 3, name);
                arca_sqlite_bind_str(st, 4, prefix);
                arca_sqlite_bind_str(st, 5, status);
                if (has_exp) arca_sqlite_bind_i64(st, 6, exp_days);
                if (has_non) arca_sqlite_bind_i64(st, 7, noncurr_days);
                arca_sqlite_step(st);
                arca_sqlite_finalize(st);

                LbgBuf out; lbg_buf_init(&out);
                lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, rid);
                lbg_buf_adds(&out, ",\"status\":\"created\"}");
                lbg_resp_json(resp, 200, out.data);
                lbg_buf_free(&out);
                return;
            }
        } else {
            const char* rule_id = slash + 1;
            if (strcmp(req->method, "PATCH") == 0) {
                char* bstr = (char*)malloc(req->body_len + 1);
                if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
                bstr[req->body_len] = '\0';
                char status[32] = {0};
                if (lbg_json_get_str(bstr, "status", status, sizeof(status))) {
                    void* st = arca_sqlite_prepare(g_lbg_db, "UPDATE lifecycle_rules SET status = ? WHERE id = ?");
                    arca_sqlite_bind_str(st, 1, status);
                    arca_sqlite_bind_str(st, 2, rule_id);
                    arca_sqlite_step(st);
                    arca_sqlite_finalize(st);
                }
                free(bstr);
                lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
                return;
            }
            if (strcmp(req->method, "DELETE") == 0) {
                void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM lifecycle_rules WHERE id = ?");
                arca_sqlite_bind_str(st, 1, rule_id);
                arca_sqlite_step(st);
                arca_sqlite_finalize(st);
                lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
                return;
            }
        }
    }

    lbg_resp_error(resp, 404, "Lifecycle route not found");
}

// Helper: find bucket by name
static bool find_bucket(const char* name, char* out_id, char* out_vis, char* out_ver) {
    void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, visibility, versioning FROM buckets WHERE name = ? LIMIT 1");
    arca_sqlite_bind_str(st, 1, name);
    if (arca_sqlite_step(st) != 1) {
        arca_sqlite_finalize(st);
        return false;
    }
    snprintf(out_id, 128, "%s", arca_sqlite_col_str(st, 0));
    snprintf(out_vis, 32, "%s", arca_sqlite_col_str(st, 1));
    snprintf(out_ver, 32, "%s", arca_sqlite_col_str(st, 2));
    arca_sqlite_finalize(st);
    return true;
}

static bool find_latest_object_id(const char* bucket_id, const char* key, char* out_oid) {
    void* st = arca_sqlite_prepare(g_lbg_db,
        "SELECT id FROM objects WHERE bucket_id = ? AND key = ? AND is_latest = 1 LIMIT 1");
    arca_sqlite_bind_str(st, 1, bucket_id);
    arca_sqlite_bind_str(st, 2, key);
    if (arca_sqlite_step(st) != 1) {
        arca_sqlite_finalize(st);
        return false;
    }
    snprintf(out_oid, 128, "%s", arca_sqlite_col_str(st, 0));
    arca_sqlite_finalize(st);
    return true;
}

// === OBJECTS (/objects/...) ===
void lbg_handle_objects(const LbgReq* req, LbgResp* resp) {
    const char* sub = req->path + strlen("/objects/");
    const char* slash = strchr(sub, '/');

    // GET /objects/:bucketName (list objects)
    if (!slash || slash[1] == '\0') {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        char bname[128];
        if (slash) {
            size_t len = (size_t)(slash - sub);
            if (len >= sizeof(bname)) len = sizeof(bname) - 1;
            memcpy(bname, sub, len);
            bname[len] = '\0';
        } else {
            snprintf(bname, sizeof(bname), "%s", sub);
        }

        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        char prefix[512] = {0}, ver_q[16] = {0};
        lbg_query_get(req->query, "prefix", prefix, sizeof(prefix));
        lbg_query_get(req->query, "versions", ver_q, sizeof(ver_q));
        bool show_versions = (strcmp(ver_q, "true") == 0);

        const char* sql = show_versions
            ? "SELECT id, key, size, content_type, etag, hash, version_id, is_latest, is_delete_marker, created_at FROM objects WHERE bucket_id = ? ORDER BY created_at DESC"
            : "SELECT id, key, size, content_type, etag, hash, version_id, is_latest, is_delete_marker, created_at FROM objects WHERE bucket_id = ? AND is_latest = 1 AND is_delete_marker = 0 ORDER BY created_at DESC";
        void* st = arca_sqlite_prepare(g_lbg_db, sql);
        arca_sqlite_bind_str(st, 1, bid);

        LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            const char* okey = arca_sqlite_col_str(st, 1);
            if (prefix[0] && strncmp(okey, prefix, strlen(prefix)) != 0) continue;
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, okey);
            char num[64]; snprintf(num, sizeof(num), ",\"size\":%lld", (long long)arca_sqlite_col_i64(st, 2));
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"contentType\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            lbg_buf_adds(&out, ",\"etag\":");
            if (arca_sqlite_col_is_null(st, 4)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            lbg_buf_adds(&out, ",\"hash\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 5));
            lbg_buf_adds(&out, ",\"versionId\":");
            if (arca_sqlite_col_is_null(st, 6)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 6));
            snprintf(num, sizeof(num), ",\"isLatest\":%s,\"isDeleteMarker\":%s",
                arca_sqlite_col_i64(st, 7) ? "true" : "false",
                arca_sqlite_col_i64(st, 8) ? "true" : "false");
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 9));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_addc(&out, ']');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    char bname[128];
    size_t blen = (size_t)(slash - sub);
    if (blen >= sizeof(bname)) blen = sizeof(bname) - 1;
    memcpy(bname, sub, blen);
    bname[blen] = '\0';

    char raw_key[1024];
    lbg_url_decode(slash + 1, raw_key, sizeof(raw_key));
    size_t klen = strlen(raw_key);

    // Sub-resource suffixes: /presign, /metadata, /tagging, /versions
    if (klen > 8 && strcmp(raw_key + klen - 8, "/presign") == 0 && strcmp(req->method, "POST") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        raw_key[klen - 8] = '\0';
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        if (strcmp(bvis, "public") == 0) {
            LbgBuf out; lbg_buf_init(&out);
            char url[1024];
            snprintf(url, sizeof(url), "http://localhost:9000/objects/%s/%s", bname, raw_key);
            lbg_buf_adds(&out, "{\"url\":"); lbg_buf_add_json_str(&out, url);
            lbg_buf_adds(&out, ",\"expiresAt\":null,\"isPublic\":true}");
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }
        int64_t expires_sec = 3600;
        if (req->body && req->body_len > 0) {
            char* bstr = (char*)malloc(req->body_len + 1);
            memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            lbg_json_get_i64(bstr, "expires", &expires_sec);
            free(bstr);
        }
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        int64_t exp_ms = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL + expires_sec * 1000LL;
        char sig[65];
        lbg_sign_presigned_url(bname, raw_key, exp_ms, sig);
        char url[1200];
        snprintf(url, sizeof(url), "http://localhost:9000/objects/%s/%s?expires=%lld&signature=%s", bname, raw_key, (long long)exp_ms, sig);
        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"url\":"); lbg_buf_add_json_str(&out, url);
        char num[64]; snprintf(num, sizeof(num), ",\"expiresAt\":%lld,\"isPublic\":false}", (long long)exp_ms);
        lbg_buf_adds(&out, num);
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (klen > 9 && strcmp(raw_key + klen - 9, "/metadata") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        raw_key[klen - 9] = '\0';
        char bid[128], bvis[32], bver[32], oid[128];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }
        if (!find_latest_object_id(bid, raw_key, oid)) { lbg_resp_error(resp, 404, "Object not found"); return; }

        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT meta_key, meta_value FROM object_metadata WHERE object_id = ?");
            arca_sqlite_bind_str(st, 1, oid);
            LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '{');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) lbg_buf_addc(&out, ',');
                first = false;
                lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                lbg_buf_addc(&out, ':');
                lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            }
            arca_sqlite_finalize(st);
            lbg_buf_addc(&out, '}');
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "PUT") == 0) {
            void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM object_metadata WHERE object_id = ?");
            arca_sqlite_bind_str(dst, 1, oid);
            arca_sqlite_step(dst);
            arca_sqlite_finalize(dst);

            // Parse flat JSON object {"k":"v",...}
            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            const char* p = bstr;
            while (*p) {
                const char* q1 = strchr(p, '"');
                if (!q1) break;
                const char* q2 = strchr(q1 + 1, '"');
                if (!q2) break;
                const char* colon = q2 + 1;
                while (*colon && isspace((unsigned char)*colon)) colon++;
                if (*colon != ':') { p = q2 + 1; continue; }
                const char* v1 = strchr(colon + 1, '"');
                if (!v1) break;
                const char* v2 = strchr(v1 + 1, '"');
                if (!v2) break;
                char mk[128], mv[256];
                size_t mkl = (size_t)(q2 - (q1 + 1)); if (mkl >= sizeof(mk)) mkl = sizeof(mk) - 1;
                size_t mvl = (size_t)(v2 - (v1 + 1)); if (mvl >= sizeof(mv)) mvl = sizeof(mv) - 1;
                memcpy(mk, q1 + 1, mkl); mk[mkl] = '\0';
                memcpy(mv, v1 + 1, mvl); mv[mvl] = '\0';
                void* ist = arca_sqlite_prepare(g_lbg_db, "INSERT INTO object_metadata (object_id, meta_key, meta_value) VALUES (?, ?, ?)");
                arca_sqlite_bind_str(ist, 1, oid);
                arca_sqlite_bind_str(ist, 2, mk);
                arca_sqlite_bind_str(ist, 3, mv);
                arca_sqlite_step(ist);
                arca_sqlite_finalize(ist);
                p = v2 + 1;
            }
            free(bstr);
            lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
    }

    if (klen > 8 && strcmp(raw_key + klen - 8, "/tagging") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        raw_key[klen - 8] = '\0';
        char bid[128], bvis[32], bver[32], oid[128];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }
        if (!find_latest_object_id(bid, raw_key, oid)) { lbg_resp_error(resp, 404, "Object not found"); return; }

        if (strcmp(req->method, "GET") == 0) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT tag_key, tag_value FROM object_tags WHERE object_id = ?");
            arca_sqlite_bind_str(st, 1, oid);
            LbgBuf out; lbg_buf_init(&out); lbg_buf_addc(&out, '{');
            bool first = true;
            while (arca_sqlite_step(st) == 1) {
                if (!first) lbg_buf_addc(&out, ',');
                first = false;
                lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
                lbg_buf_addc(&out, ':');
                lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            }
            arca_sqlite_finalize(st);
            lbg_buf_addc(&out, '}');
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }
        if (strcmp(req->method, "PUT") == 0) {
            void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM object_tags WHERE object_id = ?");
            arca_sqlite_bind_str(dst, 1, oid);
            arca_sqlite_step(dst);
            arca_sqlite_finalize(dst);

            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            const char* p = bstr;
            int count = 0;
            while (*p && count < 10) {
                const char* q1 = strchr(p, '"');
                if (!q1) break;
                const char* q2 = strchr(q1 + 1, '"');
                if (!q2) break;
                const char* colon = q2 + 1;
                while (*colon && isspace((unsigned char)*colon)) colon++;
                if (*colon != ':') { p = q2 + 1; continue; }
                const char* v1 = strchr(colon + 1, '"');
                if (!v1) break;
                const char* v2 = strchr(v1 + 1, '"');
                if (!v2) break;
                char tk[128], tv[256];
                size_t tkl = (size_t)(q2 - (q1 + 1)); if (tkl >= sizeof(tk)) tkl = sizeof(tk) - 1;
                size_t tvl = (size_t)(v2 - (v1 + 1)); if (tvl >= sizeof(tv)) tvl = sizeof(tv) - 1;
                memcpy(tk, q1 + 1, tkl); tk[tkl] = '\0';
                memcpy(tv, v1 + 1, tvl); tv[tvl] = '\0';
                void* ist = arca_sqlite_prepare(g_lbg_db, "INSERT INTO object_tags (object_id, tag_key, tag_value) VALUES (?, ?, ?)");
                arca_sqlite_bind_str(ist, 1, oid);
                arca_sqlite_bind_str(ist, 2, tk);
                arca_sqlite_bind_str(ist, 3, tv);
                arca_sqlite_step(ist);
                arca_sqlite_finalize(ist);
                count++;
                p = v2 + 1;
            }
            free(bstr);
            lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
        if (strcmp(req->method, "DELETE") == 0) {
            void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM object_tags WHERE object_id = ?");
            arca_sqlite_bind_str(dst, 1, oid);
            arca_sqlite_step(dst);
            arca_sqlite_finalize(dst);
            lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }
    }

    if (klen > 9 && strcmp(raw_key + klen - 9, "/versions") == 0 && strcmp(req->method, "GET") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        raw_key[klen - 9] = '\0';
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        void* st = arca_sqlite_prepare(g_lbg_db,
            "SELECT version_id, size, content_type, is_latest, is_delete_marker, created_at "
            "FROM objects WHERE bucket_id = ? AND key = ? ORDER BY created_at DESC");
        arca_sqlite_bind_str(st, 1, bid);
        arca_sqlite_bind_str(st, 2, raw_key);

        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"key\":"); lbg_buf_add_json_str(&out, raw_key);
        lbg_buf_adds(&out, ",\"versioning\":"); lbg_buf_add_json_str(&out, bver);
        lbg_buf_adds(&out, ",\"versions\":[");
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"versionId\":");
            if (arca_sqlite_col_is_null(st, 0)) lbg_buf_adds(&out, "null");
            else lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            char num[128];
            snprintf(num, sizeof(num), ",\"size\":%lld", (long long)arca_sqlite_col_i64(st, 1));
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"contentType\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            snprintf(num, sizeof(num), ",\"isLatest\":%s,\"isDeleteMarker\":%s",
                arca_sqlite_col_i64(st, 3) ? "true" : "false",
                arca_sqlite_col_i64(st, 4) ? "true" : "false");
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 5));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_adds(&out, "]}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    // POST /objects/:bucketName/:key?uploads OR ?uploadId=...
    if (strcmp(req->method, "POST") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        char dummy[16], upload_id[128] = {0};
        bool is_initiate = lbg_query_get(req->query, "uploads", dummy, sizeof(dummy));
        bool has_upload_id = lbg_query_get(req->query, "uploadId", upload_id, sizeof(upload_id));

        if (is_initiate) {
            char uid[64];
            lbg_uuid_v4(uid, sizeof(uid));
            const char* ct = req->content_type[0] ? req->content_type : "application/octet-stream";
            void* st = arca_sqlite_prepare(g_lbg_db,
                "INSERT INTO multipart_uploads (id, bucket_id, key, content_type) VALUES (?, ?, ?, ?)");
            arca_sqlite_bind_str(st, 1, uid);
            arca_sqlite_bind_str(st, 2, bid);
            arca_sqlite_bind_str(st, 3, raw_key);
            arca_sqlite_bind_str(st, 4, ct);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);

            char mp_dir[700];
            snprintf(mp_dir, sizeof(mp_dir), "%s/multipart/%s", g_lbg_storage_dir, uid);
            lbg_mkdir_p(mp_dir);

            LbgBuf out; lbg_buf_init(&out);
            lbg_buf_adds(&out, "{\"uploadId\":"); lbg_buf_add_json_str(&out, uid);
            lbg_buf_adds(&out, ",\"bucket\":"); lbg_buf_add_json_str(&out, bname);
            lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, raw_key);
            lbg_buf_addc(&out, '}');
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }

        if (has_upload_id && upload_id[0]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT content_type FROM multipart_uploads WHERE id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, upload_id);
            if (arca_sqlite_step(st) != 1) {
                arca_sqlite_finalize(st);
                lbg_resp_error(resp, 404, "Upload not found");
                return;
            }
            char ct[128];
            snprintf(ct, sizeof(ct), "%s", arca_sqlite_col_is_null(st, 0) ? "application/octet-stream" : arca_sqlite_col_str(st, 0));
            arca_sqlite_finalize(st);

            // Assemble parts in order
            void* pst = arca_sqlite_prepare(g_lbg_db,
                "SELECT part_number, size FROM upload_parts WHERE upload_id = ? ORDER BY part_number ASC");
            arca_sqlite_bind_str(pst, 1, upload_id);

            LbgBuf assembled;
            lbg_buf_init(&assembled);
            int part_count = 0;
            while (arca_sqlite_step(pst) == 1) {
                int64_t pnum = arca_sqlite_col_i64(pst, 0);
                char ppath[700];
                snprintf(ppath, sizeof(ppath), "%s/multipart/%s/%lld", g_lbg_storage_dir, upload_id, (long long)pnum);
                FILE* pf = fopen(ppath, "rb");
                if (pf) {
                    fseek(pf, 0, SEEK_END);
                    long psz = ftell(pf);
                    fseek(pf, 0, SEEK_SET);
                    if (psz > 0) {
                        uint8_t* tmp = (uint8_t*)malloc((size_t)psz);
                        size_t rd = fread(tmp, 1, (size_t)psz, pf);
                        lbg_buf_append(&assembled, (const char*)tmp, rd);
                        free(tmp);
                    }
                    fclose(pf);
                    unlink(ppath);
                }
                part_count++;
            }
            arca_sqlite_finalize(pst);
            if (part_count == 0) {
                lbg_buf_free(&assembled);
                lbg_resp_error(resp, 400, "No parts uploaded");
                return;
            }

            char ver_id[64] = {0};
            if (strcmp(bver, "enabled") == 0) lbg_uuid_v4(ver_id, sizeof(ver_id));

            char hash_input[1200];
            if (ver_id[0]) snprintf(hash_input, sizeof(hash_input), "%s/%s/%s", bname, raw_key, ver_id);
            else snprintf(hash_input, sizeof(hash_input), "%s/%s", bname, raw_key);
            char storage_hash[65];
            lbg_sha256_bytes_hex((const uint8_t*)hash_input, strlen(hash_input), storage_hash);

            char etag[65];
            lbg_sha256_bytes_hex((const uint8_t*)assembled.data, assembled.len, etag);
            write_blob_file(storage_hash, (const uint8_t*)assembled.data, assembled.len);

            if (strcmp(bver, "enabled") == 0) {
                void* ust = arca_sqlite_prepare(g_lbg_db, "UPDATE objects SET is_latest = 0 WHERE bucket_id = ? AND key = ?");
                arca_sqlite_bind_str(ust, 1, bid);
                arca_sqlite_bind_str(ust, 2, raw_key);
                arca_sqlite_step(ust);
                arca_sqlite_finalize(ust);
            } else {
                void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM objects WHERE bucket_id = ? AND key = ? AND version_id IS NULL");
                arca_sqlite_bind_str(dst, 1, bid);
                arca_sqlite_bind_str(dst, 2, raw_key);
                arca_sqlite_step(dst);
                arca_sqlite_finalize(dst);
            }

            char oid[64];
            lbg_uuid_v4(oid, sizeof(oid));
            void* ist = arca_sqlite_prepare(g_lbg_db,
                "INSERT INTO objects (id, bucket_id, key, size, content_type, etag, hash, version_id, is_latest, is_delete_marker) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 1, 0)");
            arca_sqlite_bind_str(ist, 1, oid);
            arca_sqlite_bind_str(ist, 2, bid);
            arca_sqlite_bind_str(ist, 3, raw_key);
            arca_sqlite_bind_i64(ist, 4, (int64_t)assembled.len);
            arca_sqlite_bind_str(ist, 5, ct);
            arca_sqlite_bind_str(ist, 6, etag);
            arca_sqlite_bind_str(ist, 7, storage_hash);
            if (ver_id[0]) arca_sqlite_bind_str(ist, 8, ver_id);
            arca_sqlite_step(ist);
            arca_sqlite_finalize(ist);

            void* mst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM multipart_uploads WHERE id = ?");
            arca_sqlite_bind_str(mst, 1, upload_id);
            arca_sqlite_step(mst);
            arca_sqlite_finalize(mst);

            size_t total_sz = assembled.len;
            lbg_buf_free(&assembled);

            LbgBuf out; lbg_buf_init(&out);
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, oid);
            lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, raw_key);
            char num[64]; snprintf(num, sizeof(num), ",\"size\":%zu", total_sz);
            lbg_buf_adds(&out, num);
            lbg_buf_adds(&out, ",\"etag\":"); lbg_buf_add_json_str(&out, etag);
            lbg_buf_adds(&out, ",\"status\":\"completed\"}");
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }
    }

    // PUT /objects/:bucketName/:key (upload part OR single part upload)
    if (strcmp(req->method, "PUT") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        char upload_id[128] = {0}, part_str[32] = {0};
        lbg_query_get(req->query, "uploadId", upload_id, sizeof(upload_id));
        lbg_query_get(req->query, "partNumber", part_str, sizeof(part_str));
        int64_t part_num = part_str[0] ? strtoll(part_str, NULL, 10) : 0;

        if (upload_id[0] && part_num > 0) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id FROM multipart_uploads WHERE id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, upload_id);
            int rc = arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            if (rc != 1) { lbg_resp_error(resp, 404, "UploadId not found"); return; }

            char ppath[700];
            snprintf(ppath, sizeof(ppath), "%s/multipart/%s/%lld", g_lbg_storage_dir, upload_id, (long long)part_num);
            FILE* pf = fopen(ppath, "wb");
            if (!pf) { lbg_resp_error(resp, 500, "Failed to write part"); return; }
            if (req->body && req->body_len > 0) fwrite(req->body, 1, req->body_len, pf);
            fclose(pf);

            char etag[65];
            lbg_sha256_bytes_hex(req->body, req->body_len, etag);

            st = arca_sqlite_prepare(g_lbg_db,
                "INSERT INTO upload_parts (upload_id, part_number, etag, size, hash) VALUES (?, ?, ?, ?, ?) "
                "ON CONFLICT(upload_id, part_number) DO UPDATE SET etag=excluded.etag, size=excluded.size, hash=excluded.hash");
            arca_sqlite_bind_str(st, 1, upload_id);
            arca_sqlite_bind_i64(st, 2, part_num);
            arca_sqlite_bind_str(st, 3, etag);
            arca_sqlite_bind_i64(st, 4, (int64_t)req->body_len);
            arca_sqlite_bind_str(st, 5, etag);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);

            LbgBuf out; lbg_buf_init(&out);
            char num[64]; snprintf(num, sizeof(num), "{\"status\":\"part_uploaded\",\"partNumber\":%lld,\"etag\":", (long long)part_num);
            lbg_buf_adds(&out, num);
            lbg_buf_add_json_str(&out, etag);
            lbg_buf_addc(&out, '}');
            lbg_resp_json(resp, 200, out.data);
            lbg_buf_free(&out);
            return;
        }

        // Single-part upload
        char ver_id[64] = {0};
        if (strcmp(bver, "enabled") == 0) lbg_uuid_v4(ver_id, sizeof(ver_id));

        char hash_input[1200];
        if (ver_id[0]) snprintf(hash_input, sizeof(hash_input), "%s/%s/%s", bname, raw_key, ver_id);
        else snprintf(hash_input, sizeof(hash_input), "%s/%s", bname, raw_key);
        char storage_hash[65];
        lbg_sha256_bytes_hex((const uint8_t*)hash_input, strlen(hash_input), storage_hash);

        char etag[65];
        lbg_sha256_bytes_hex(req->body, req->body_len, etag);
        const char* ct = req->content_type[0] ? req->content_type : "application/octet-stream";
        write_blob_file(storage_hash, req->body, req->body_len);

        if (strcmp(bver, "enabled") == 0) {
            void* ust = arca_sqlite_prepare(g_lbg_db, "UPDATE objects SET is_latest = 0 WHERE bucket_id = ? AND key = ?");
            arca_sqlite_bind_str(ust, 1, bid);
            arca_sqlite_bind_str(ust, 2, raw_key);
            arca_sqlite_step(ust);
            arca_sqlite_finalize(ust);
        } else {
            void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM objects WHERE bucket_id = ? AND key = ? AND version_id IS NULL");
            arca_sqlite_bind_str(dst, 1, bid);
            arca_sqlite_bind_str(dst, 2, raw_key);
            arca_sqlite_step(dst);
            arca_sqlite_finalize(dst);
        }

        char oid[64];
        lbg_uuid_v4(oid, sizeof(oid));
        void* ist = arca_sqlite_prepare(g_lbg_db,
            "INSERT INTO objects (id, bucket_id, key, size, content_type, etag, hash, version_id, is_latest, is_delete_marker) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 1, 0)");
        arca_sqlite_bind_str(ist, 1, oid);
        arca_sqlite_bind_str(ist, 2, bid);
        arca_sqlite_bind_str(ist, 3, raw_key);
        arca_sqlite_bind_i64(ist, 4, (int64_t)req->body_len);
        arca_sqlite_bind_str(ist, 5, ct);
        arca_sqlite_bind_str(ist, 6, etag);
        arca_sqlite_bind_str(ist, 7, storage_hash);
        if (ver_id[0]) arca_sqlite_bind_str(ist, 8, ver_id);
        arca_sqlite_step(ist);
        arca_sqlite_finalize(ist);

        LbgBuf out; lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, oid);
        lbg_buf_adds(&out, ",\"key\":"); lbg_buf_add_json_str(&out, raw_key);
        char num[64]; snprintf(num, sizeof(num), ",\"size\":%zu", req->body_len);
        lbg_buf_adds(&out, num);
        lbg_buf_adds(&out, ",\"versionId\":");
        if (ver_id[0]) lbg_buf_add_json_str(&out, ver_id); else lbg_buf_adds(&out, "null");
        lbg_buf_adds(&out, ",\"etag\":"); lbg_buf_add_json_str(&out, etag);
        lbg_buf_adds(&out, ",\"status\":\"uploaded\"}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    // GET /objects/:bucketName/:key
    if (strcmp(req->method, "GET") == 0) {
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        if (strcmp(bvis, "public") != 0) {
            char exp_str[64] = {0}, sig[128] = {0};
            lbg_query_get(req->query, "expires", exp_str, sizeof(exp_str));
            lbg_query_get(req->query, "signature", sig, sizeof(sig));
            if (!exp_str[0] || !sig[0]) {
                // Also allow authenticated admin/user Bearer token for convenience
                LbgUser u;
                if (lbg_auth_verify_req(req, &u) != 0) {
                    lbg_resp_text(resp, 401, "Unauthorized: This bucket is private. Presigned URL required.");
                    return;
                }
            } else if (lbg_verify_presigned_url(bname, raw_key, exp_str, sig) != 0) {
                lbg_resp_text(resp, 403, "Unauthorized: Invalid or expired signature");
                return;
            }
        }

        char req_ver[128] = {0};
        lbg_query_get(req->query, "versionId", req_ver, sizeof(req_ver));
        void* st = NULL;
        if (req_ver[0]) {
            st = arca_sqlite_prepare(g_lbg_db,
                "SELECT hash, content_type, version_id, is_delete_marker FROM objects WHERE bucket_id = ? AND key = ? AND version_id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, bid);
            arca_sqlite_bind_str(st, 2, raw_key);
            arca_sqlite_bind_str(st, 3, req_ver);
        } else {
            st = arca_sqlite_prepare(g_lbg_db,
                "SELECT hash, content_type, version_id, is_delete_marker FROM objects WHERE bucket_id = ? AND key = ? AND is_latest = 1 LIMIT 1");
            arca_sqlite_bind_str(st, 1, bid);
            arca_sqlite_bind_str(st, 2, raw_key);
        }

        if (arca_sqlite_step(st) != 1) {
            arca_sqlite_finalize(st);
            lbg_resp_error(resp, 404, "Object not found");
            return;
        }
        char ohash[128], oct[128], over[128] = {0};
        snprintf(ohash, sizeof(ohash), "%s", arca_sqlite_col_str(st, 0));
        snprintf(oct, sizeof(oct), "%s", arca_sqlite_col_is_null(st, 1) ? "application/octet-stream" : arca_sqlite_col_str(st, 1));
        if (!arca_sqlite_col_is_null(st, 2)) snprintf(over, sizeof(over), "%s", arca_sqlite_col_str(st, 2));
        int64_t is_del = arca_sqlite_col_i64(st, 3);
        arca_sqlite_finalize(st);

        if (is_del) {
            lbg_resp_error(resp, 404, "Object has been deleted (delete marker)");
            return;
        }

        size_t blob_len = 0;
        uint8_t* blob = read_blob_file(ohash, &blob_len);
        if (!blob) {
            lbg_resp_error(resp, 404, "Object blob missing on disk");
            return;
        }

        const char* ct = detect_mime(raw_key, oct);
        const char* fname = strrchr(raw_key, '/');
        fname = fname ? fname + 1 : raw_key;
        char view_q[16] = {0};
        lbg_query_get(req->query, "view", view_q, sizeof(view_q));
        bool is_media = (strncmp(ct, "image/", 6) == 0 || strncmp(ct, "video/", 6) == 0 ||
                         strncmp(ct, "audio/", 6) == 0 || strcmp(ct, "application/pdf") == 0 ||
                         strncmp(ct, "text/", 5) == 0);
        resp->status = 200;
        snprintf(resp->content_type, sizeof(resp->content_type), "%s", ct);
        if (strcmp(view_q, "true") == 0 || is_media) {
            if (over[0]) snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Content-Disposition: inline\r\nx-amz-version-id: %s\r\n", over);
            else snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Content-Disposition: inline\r\n");
        } else {
            if (over[0]) snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Content-Disposition: attachment; filename=\"%s\"\r\nx-amz-version-id: %s\r\n", fname, over);
            else snprintf(resp->extra_headers, sizeof(resp->extra_headers), "Content-Disposition: attachment; filename=\"%s\"\r\n", fname);
        }
        resp->body = blob;
        resp->body_len = blob_len;
        resp->owns_body = true;
        return;
    }

    // DELETE /objects/:bucketName/:key
    if (strcmp(req->method, "DELETE") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        char bid[128], bvis[32], bver[32];
        if (!find_bucket(bname, bid, bvis, bver)) { lbg_resp_error(resp, 404, "Bucket not found"); return; }

        char upload_id[128] = {0}, req_ver[128] = {0};
        lbg_query_get(req->query, "uploadId", upload_id, sizeof(upload_id));
        lbg_query_get(req->query, "versionId", req_ver, sizeof(req_ver));

        if (upload_id[0]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM multipart_uploads WHERE id = ?");
            arca_sqlite_bind_str(st, 1, upload_id);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"aborted\"}");
            return;
        }

        if (req_ver[0]) {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, hash FROM objects WHERE bucket_id = ? AND key = ? AND version_id = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, bid);
            arca_sqlite_bind_str(st, 2, raw_key);
            arca_sqlite_bind_str(st, 3, req_ver);
            if (arca_sqlite_step(st) == 1) {
                const char* oid = arca_sqlite_col_str(st, 0);
                const char* ohash = arca_sqlite_col_str(st, 1);
                delete_blob_file(ohash);
                void* dst = arca_sqlite_prepare(g_lbg_db, "DELETE FROM objects WHERE id = ?");
                arca_sqlite_bind_str(dst, 1, oid);
                arca_sqlite_step(dst);
                arca_sqlite_finalize(dst);
            }
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
            return;
        }

        if (strcmp(bver, "enabled") == 0) {
            void* ust = arca_sqlite_prepare(g_lbg_db, "UPDATE objects SET is_latest = 0 WHERE bucket_id = ? AND key = ?");
            arca_sqlite_bind_str(ust, 1, bid);
            arca_sqlite_bind_str(ust, 2, raw_key);
            arca_sqlite_step(ust);
            arca_sqlite_finalize(ust);

            char oid[64], ver_id[64];
            lbg_uuid_v4(oid, sizeof(oid));
            lbg_uuid_v4(ver_id, sizeof(ver_id));
            void* ist = arca_sqlite_prepare(g_lbg_db,
                "INSERT INTO objects (id, bucket_id, key, size, content_type, hash, version_id, is_latest, is_delete_marker) "
                "VALUES (?, ?, ?, 0, 'application/x-delete-marker', ?, ?, 1, 1)");
            arca_sqlite_bind_str(ist, 1, oid);
            arca_sqlite_bind_str(ist, 2, bid);
            arca_sqlite_bind_str(ist, 3, raw_key);
            arca_sqlite_bind_str(ist, 4, ver_id);
            arca_sqlite_bind_str(ist, 5, ver_id);
            arca_sqlite_step(ist);
            arca_sqlite_finalize(ist);
            lbg_resp_json(resp, 200, "{\"status\":\"delete_marker_created\"}");
            return;
        }

        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT hash FROM objects WHERE bucket_id = ? AND key = ?");
        arca_sqlite_bind_str(st, 1, bid);
        arca_sqlite_bind_str(st, 2, raw_key);
        while (arca_sqlite_step(st) == 1) {
            delete_blob_file(arca_sqlite_col_str(st, 0));
        }
        arca_sqlite_finalize(st);

        st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM objects WHERE bucket_id = ? AND key = ?");
        arca_sqlite_bind_str(st, 1, bid);
        arca_sqlite_bind_str(st, 2, raw_key);
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
        return;
    }

    lbg_resp_error(resp, 405, "Method not allowed");
}
