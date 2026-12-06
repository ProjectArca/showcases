#include "lumbung_common.h"
#include <openssl/evp.h>

static int64_t lbg_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static const char* get_admin_username(void) {
    const char* v = getenv("ADMIN_USERNAME");
    return (v && v[0]) ? v : "admin@mail.com";
}

static const char* get_admin_password(void) {
    const char* v = getenv("ADMIN_PASSWORD");
    return (v && v[0]) ? v : "lumbungs3admin";
}

static const char* get_signing_secret(void) {
    const char* v = getenv("SIGNING_SECRET");
    return (v && v[0]) ? v : "lumbung-secret-key-123";
}

void lbg_uuid_v4(char* out, size_t out_sz) {
    uint8_t b[16];
    arca_csprng_bytes(b, sizeof(b));
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    snprintf(out, out_sz,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

void lbg_sha256_bytes_hex(const uint8_t* data, size_t len, char* out_hex) {
    uint8_t digest[32];
    unsigned int dlen = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    if (len > 0 && data) {
        EVP_DigestUpdate(ctx, data, len);
    }
    EVP_DigestFinal_ex(ctx, digest, &dlen);
    EVP_MD_CTX_free(ctx);

    static const char hex[] = "0123456789abcdef";
    for (unsigned int i = 0; i < dlen; i++) {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0x0f];
        out_hex[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    out_hex[dlen * 2] = '\0';
}

static const char b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char* lbg_b64_encode(const uint8_t* in, size_t len) {
    size_t out_len = 4 * ((len + 2) / 3);
    char* out = (char*)malloc(out_len + 1);
    if (!out) return NULL;
    size_t i = 0, j = 0;
    while (i < len) {
        uint32_t a = i < len ? in[i++] : 0;
        uint32_t b = i < len ? in[i++] : 0;
        uint32_t c = i < len ? in[i++] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;
        out[j++] = b64_table[(triple >> 18) & 0x3F];
        out[j++] = b64_table[(triple >> 12) & 0x3F];
        out[j++] = b64_table[(triple >> 6) & 0x3F];
        out[j++] = b64_table[triple & 0x3F];
    }
    size_t mod = len % 3;
    if (mod == 1) { out[out_len - 1] = '='; out[out_len - 2] = '='; }
    else if (mod == 2) { out[out_len - 1] = '='; }
    out[out_len] = '\0';
    return out;
}

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static char* lbg_b64_decode(const char* in, size_t* out_len) {
    size_t len = strlen(in);
    if (len % 4 != 0) return NULL;
    size_t olen = (len / 4) * 3;
    if (len >= 1 && in[len - 1] == '=') olen--;
    if (len >= 2 && in[len - 2] == '=') olen--;
    char* out = (char*)malloc(olen + 1);
    if (!out) return NULL;
    size_t i = 0, j = 0;
    while (i < len) {
        int a = b64_val((unsigned char)in[i++]);
        int b = b64_val((unsigned char)in[i++]);
        int c = in[i] == '=' ? (i++, 0) : b64_val((unsigned char)in[i++]);
        int d = in[i] == '=' ? (i++, 0) : b64_val((unsigned char)in[i++]);
        if (a < 0 || b < 0 || c < 0 || d < 0) { free(out); return NULL; }
        uint32_t triple = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        if (j < olen) out[j++] = (char)((triple >> 16) & 0xFF);
        if (j < olen) out[j++] = (char)((triple >> 8) & 0xFF);
        if (j < olen) out[j++] = (char)(triple & 0xFF);
    }
    out[olen] = '\0';
    if (out_len) *out_len = olen;
    return out;
}

// Simple JSON extractors
bool lbg_json_get_str(const char* json, const char* key, char* out, size_t out_sz) {
    if (!json || !key || !out || out_sz == 0) return false;
    out[0] = '\0';
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    while (p) {
        const char* after = p + strlen(pat);
        while (*after && isspace((unsigned char)*after)) after++;
        if (*after == ':') {
            after++;
            while (*after && isspace((unsigned char)*after)) after++;
            if (*after == '"') {
                after++;
                size_t idx = 0;
                while (*after && *after != '"' && idx + 1 < out_sz) {
                    if (*after == '\\' && *(after + 1)) {
                        after++;
                        if (*after == 'n') out[idx++] = '\n';
                        else if (*after == 'r') out[idx++] = '\r';
                        else if (*after == 't') out[idx++] = '\t';
                        else out[idx++] = *after;
                    } else {
                        out[idx++] = *after;
                    }
                    after++;
                }
                out[idx] = '\0';
                return true;
            }
            return false;
        }
        p = strstr(p + 1, pat);
    }
    return false;
}

bool lbg_json_get_i64(const char* json, const char* key, int64_t* out) {
    if (!json || !key || !out) return false;
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    while (p) {
        const char* after = p + strlen(pat);
        while (*after && isspace((unsigned char)*after)) after++;
        if (*after == ':') {
            after++;
            while (*after && isspace((unsigned char)*after)) after++;
            if (*after == '-' || isdigit((unsigned char)*after)) {
                *out = strtoll(after, NULL, 10);
                return true;
            }
            return false;
        }
        p = strstr(p + 1, pat);
    }
    return false;
}

void lbg_url_decode(const char* src, char* dst, size_t dst_sz) {
    size_t i = 0;
    while (*src && i + 1 < dst_sz) {
        if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = { src[1], src[2], '\0' };
            dst[i++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else if (*src == '+') {
            dst[i++] = ' ';
            src++;
        } else {
            dst[i++] = *src++;
        }
    }
    dst[i] = '\0';
}

bool lbg_query_get(const char* query, const char* key, char* out, size_t out_sz) {
    if (!query || !key || !out || out_sz == 0) return false;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char* p = query;
    while (*p) {
        const char* amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len >= klen && strncmp(p, key, klen) == 0 && (seg_len == klen || p[klen] == '=')) {
            if (seg_len == klen) {
                out[0] = '\0';
                return true;
            }
            char raw[1024];
            size_t vlen = seg_len - klen - 1;
            if (vlen >= sizeof(raw)) vlen = sizeof(raw) - 1;
            memcpy(raw, p + klen + 1, vlen);
            raw[vlen] = '\0';
            lbg_url_decode(raw, out, out_sz);
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

static void sign_token(const char* username, int64_t expires_at, const char* role, const char* user_id, char* out_token, size_t out_sz) {
    LbgBuf payload;
    lbg_buf_init(&payload);
    lbg_buf_adds(&payload, "{\"username\":");
    lbg_buf_add_json_str(&payload, username);
    char num[64];
    snprintf(num, sizeof(num), ",\"expiresAt\":%lld", (long long)expires_at);
    lbg_buf_adds(&payload, num);
    lbg_buf_adds(&payload, ",\"role\":");
    lbg_buf_add_json_str(&payload, role);
    lbg_buf_adds(&payload, ",\"userId\":");
    if (user_id && user_id[0]) lbg_buf_add_json_str(&payload, user_id);
    else lbg_buf_adds(&payload, "null");
    lbg_buf_addc(&payload, '}');

    char* b64 = lbg_b64_encode((const uint8_t*)payload.data, payload.len);
    lbg_buf_free(&payload);

    LbgBuf to_sign;
    lbg_buf_init(&to_sign);
    lbg_buf_adds(&to_sign, b64);
    lbg_buf_adds(&to_sign, get_admin_password());

    char sig[65];
    lbg_sha256_bytes_hex((const uint8_t*)to_sign.data, to_sign.len, sig);
    lbg_buf_free(&to_sign);

    snprintf(out_token, out_sz, "%s.%s", b64, sig);
    free(b64);
}

int lbg_auth_verify_req(const LbgReq* req, LbgUser* out_user) {
    memset(out_user, 0, sizeof(*out_user));
    if (strncmp(req->auth_header, "Bearer ", 7) != 0) {
        return -1;
    }
    const char* token = req->auth_header + 7;
    const char* dot = strchr(token, '.');
    if (!dot || strchr(dot + 1, '.') != NULL) return -1;

    size_t b64_len = (size_t)(dot - token);
    char* b64 = (char*)malloc(b64_len + 1);
    if (!b64) return -1;
    memcpy(b64, token, b64_len);
    b64[b64_len] = '\0';

    LbgBuf to_sign;
    lbg_buf_init(&to_sign);
    lbg_buf_adds(&to_sign, b64);
    lbg_buf_adds(&to_sign, get_admin_password());
    char expected[65];
    lbg_sha256_bytes_hex((const uint8_t*)to_sign.data, to_sign.len, expected);
    lbg_buf_free(&to_sign);

    if (strcmp(dot + 1, expected) != 0) {
        free(b64);
        return -1;
    }

    char* json = lbg_b64_decode(b64, NULL);
    free(b64);
    if (!json) return -1;

    int64_t expires_at = 0;
    if (lbg_json_get_i64(json, "expiresAt", &expires_at) && expires_at > 0 && lbg_now_ms() > expires_at) {
        free(json);
        return -1;
    }

    lbg_json_get_str(json, "username", out_user->username, sizeof(out_user->username));
    lbg_json_get_str(json, "role", out_user->role, sizeof(out_user->role));
    if (!lbg_json_get_str(json, "userId", out_user->user_id, sizeof(out_user->user_id))) {
        out_user->user_id[0] = '\0';
        out_user->is_admin_null_user = true;
    }
    out_user->authenticated = true;
    free(json);
    return 0;
}

int lbg_auth_require_superadmin(const LbgReq* req, LbgUser* out_user) {
    if (lbg_auth_verify_req(req, out_user) != 0) return -1;
    if (strcmp(out_user->role, "admin") != 0) return -2;
    return 0;
}

void lbg_sign_presigned_url(const char* bucket, const char* key, int64_t expires_ms, char* out_sig) {
    LbgBuf buf;
    lbg_buf_init(&buf);
    lbg_buf_adds(&buf, get_signing_secret());
    lbg_buf_addc(&buf, ':');
    lbg_buf_adds(&buf, bucket);
    lbg_buf_addc(&buf, '/');
    lbg_buf_adds(&buf, key);
    char num[64];
    snprintf(num, sizeof(num), "?expires=%lld", (long long)expires_ms);
    lbg_buf_adds(&buf, num);
    lbg_sha256_bytes_hex((const uint8_t*)buf.data, buf.len, out_sig);
    lbg_buf_free(&buf);
}

int lbg_verify_presigned_url(const char* bucket, const char* key, const char* expires_str, const char* sig) {
    if (!expires_str || !sig || !expires_str[0] || !sig[0]) return -1;
    int64_t expires_ms = strtoll(expires_str, NULL, 10);
    if (expires_ms <= 0 || lbg_now_ms() > expires_ms) return -1;
    char expected[65];
    lbg_sign_presigned_url(bucket, key, expires_ms, expected);
    return (strcmp(sig, expected) == 0) ? 0 : -1;
}

void lbg_handle_auth(const LbgReq* req, LbgResp* resp) {
    const char* sub = req->path + strlen("/api/auth");
    char* body_str = (char*)malloc(req->body_len + 1);
    if (req->body && req->body_len > 0) memcpy(body_str, req->body, req->body_len);
    body_str[req->body_len] = '\0';

    if (strcmp(req->method, "POST") == 0 && strcmp(sub, "/register") == 0) {
        char username[128], email[128], password[128];
        if (!lbg_json_get_str(body_str, "username", username, sizeof(username)) ||
            !lbg_json_get_str(body_str, "email", email, sizeof(email)) ||
            !lbg_json_get_str(body_str, "password", password, sizeof(password)) ||
            !username[0] || !email[0] || !password[0]) {
            free(body_str);
            lbg_resp_error(resp, 400, "Missing required fields");
            return;
        }
        // Check existing username
        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id FROM users WHERE username = ? LIMIT 1");
        arca_sqlite_bind_str(st, 1, username);
        int rc = arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        if (rc == 1) { free(body_str); lbg_resp_error(resp, 400, "Username already taken"); return; }

        st = arca_sqlite_prepare(g_lbg_db, "SELECT id FROM users WHERE email = ? LIMIT 1");
        arca_sqlite_bind_str(st, 1, email);
        rc = arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        if (rc == 1) { free(body_str); lbg_resp_error(resp, 400, "Email already registered"); return; }

        char id[64], salt[64];
        lbg_uuid_v4(id, sizeof(id));
        lbg_uuid_v4(salt, sizeof(salt));

        LbgBuf pw_salt;
        lbg_buf_init(&pw_salt);
        lbg_buf_adds(&pw_salt, password);
        lbg_buf_adds(&pw_salt, salt);
        char pw_hash[65];
        lbg_sha256_bytes_hex((const uint8_t*)pw_salt.data, pw_salt.len, pw_hash);
        lbg_buf_free(&pw_salt);

        st = arca_sqlite_prepare(g_lbg_db,
            "INSERT INTO users (id, username, email, password_hash, salt, role, status) VALUES (?, ?, ?, ?, ?, 'user', 'active')");
        arca_sqlite_bind_str(st, 1, id);
        arca_sqlite_bind_str(st, 2, username);
        arca_sqlite_bind_str(st, 3, email);
        arca_sqlite_bind_str(st, 4, pw_hash);
        arca_sqlite_bind_str(st, 5, salt);
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);

        free(body_str);
        lbg_resp_json(resp, 200, "{\"status\":\"success\",\"message\":\"User registered successfully\"}");
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(sub, "/login") == 0) {
        char email[128], password[128];
        lbg_json_get_str(body_str, "email", email, sizeof(email));
        lbg_json_get_str(body_str, "password", password, sizeof(password));
        free(body_str);

        char username[128] = {0};
        char role[32] = "user";
        char user_id[128] = {0};

        if (strcmp(email, get_admin_username()) == 0 && strcmp(password, get_admin_password()) == 0) {
            snprintf(role, sizeof(role), "admin");
            snprintf(username, sizeof(username), "%s", get_admin_username());
        } else {
            void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, username, password_hash, salt, role, status FROM users WHERE email = ? LIMIT 1");
            arca_sqlite_bind_str(st, 1, email);
            if (arca_sqlite_step(st) != 1) {
                arca_sqlite_finalize(st);
                lbg_resp_error(resp, 401, "Invalid email or password");
                return;
            }
            char db_id[128], db_uname[128], db_hash[128], db_salt[128], db_role[32], db_status[32];
            snprintf(db_id, sizeof(db_id), "%s", arca_sqlite_col_str(st, 0));
            snprintf(db_uname, sizeof(db_uname), "%s", arca_sqlite_col_str(st, 1));
            snprintf(db_hash, sizeof(db_hash), "%s", arca_sqlite_col_str(st, 2));
            snprintf(db_salt, sizeof(db_salt), "%s", arca_sqlite_col_str(st, 3));
            snprintf(db_role, sizeof(db_role), "%s", arca_sqlite_col_str(st, 4));
            snprintf(db_status, sizeof(db_status), "%s", arca_sqlite_col_str(st, 5));
            arca_sqlite_finalize(st);

            if (strcmp(db_status, "inactive") == 0) {
                lbg_resp_error(resp, 403, "Account has been deactivated by an administrator");
                return;
            }

            LbgBuf pw_salt;
            lbg_buf_init(&pw_salt);
            lbg_buf_adds(&pw_salt, password);
            lbg_buf_adds(&pw_salt, db_salt);
            char computed[65];
            lbg_sha256_bytes_hex((const uint8_t*)pw_salt.data, pw_salt.len, computed);
            lbg_buf_free(&pw_salt);

            if (strcmp(computed, db_hash) != 0) {
                lbg_resp_error(resp, 401, "Invalid email or password");
                return;
            }
            snprintf(username, sizeof(username), "%s", db_uname);
            snprintf(user_id, sizeof(user_id), "%s", db_id);
            snprintf(role, sizeof(role), "%s", db_role[0] ? db_role : "user");
        }

        int64_t expires_at = lbg_now_ms() + 7LL * 24LL * 3600LL * 1000LL;
        char token[2048];
        sign_token(username, expires_at, role, user_id, token, sizeof(token));

        LbgBuf out;
        lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"token\":");
        lbg_buf_add_json_str(&out, token);
        lbg_buf_adds(&out, ",\"username\":");
        lbg_buf_add_json_str(&out, username);
        lbg_buf_adds(&out, ",\"role\":");
        lbg_buf_add_json_str(&out, role);
        char num[64];
        snprintf(num, sizeof(num), ",\"expiresAt\":%lld,\"status\":\"success\"}", (long long)expires_at);
        lbg_buf_adds(&out, num);
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    free(body_str);

    if (strcmp(req->method, "GET") == 0 && strcmp(sub, "/verify") == 0) {
        LbgUser u;
        if (lbg_auth_verify_req(req, &u) != 0) {
            lbg_resp_error(resp, 401, "Unauthorized: Invalid or expired token");
            return;
        }
        LbgBuf out;
        lbg_buf_init(&out);
        lbg_buf_adds(&out, "{\"valid\":true,\"user\":{\"username\":");
        lbg_buf_add_json_str(&out, u.username);
        lbg_buf_adds(&out, ",\"role\":");
        lbg_buf_add_json_str(&out, u.role);
        lbg_buf_adds(&out, ",\"userId\":");
        if (u.user_id[0]) lbg_buf_add_json_str(&out, u.user_id);
        else lbg_buf_adds(&out, "null");
        lbg_buf_adds(&out, "}}");
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(sub, "/users") == 0) {
        LbgUser u;
        int rc = lbg_auth_require_superadmin(req, &u);
        if (rc == -1) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        if (rc == -2) { lbg_resp_error(resp, 403, "Forbidden: Requires super admin privileges"); return; }

        void* st = arca_sqlite_prepare(g_lbg_db, "SELECT id, username, email, role, status, created_at FROM users ORDER BY created_at DESC");
        LbgBuf out;
        lbg_buf_init(&out);
        lbg_buf_addc(&out, '[');
        bool first = true;
        while (arca_sqlite_step(st) == 1) {
            if (!first) lbg_buf_addc(&out, ',');
            first = false;
            lbg_buf_adds(&out, "{\"id\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 0));
            lbg_buf_adds(&out, ",\"username\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 1));
            lbg_buf_adds(&out, ",\"email\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 2));
            lbg_buf_adds(&out, ",\"role\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 3));
            lbg_buf_adds(&out, ",\"status\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 4));
            lbg_buf_adds(&out, ",\"createdAt\":"); lbg_buf_add_json_str(&out, arca_sqlite_col_str(st, 5));
            lbg_buf_addc(&out, '}');
        }
        arca_sqlite_finalize(st);
        lbg_buf_addc(&out, ']');
        lbg_resp_json(resp, 200, out.data);
        lbg_buf_free(&out);
        return;
    }

    // PATCH /api/auth/users/:id/status
    if (strcmp(req->method, "PATCH") == 0 && strncmp(sub, "/users/", 7) == 0) {
        const char* id_start = sub + 7;
        const char* slash = strstr(id_start, "/status");
        if (slash && strcmp(slash, "/status") == 0) {
            LbgUser u;
            int rc = lbg_auth_require_superadmin(req, &u);
            if (rc == -1) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
            if (rc == -2) { lbg_resp_error(resp, 403, "Forbidden"); return; }

            char uid[128];
            size_t ulen = (size_t)(slash - id_start);
            if (ulen >= sizeof(uid)) ulen = sizeof(uid) - 1;
            memcpy(uid, id_start, ulen);
            uid[ulen] = '\0';

            char* bstr = (char*)malloc(req->body_len + 1);
            if (req->body && req->body_len > 0) memcpy(bstr, req->body, req->body_len);
            bstr[req->body_len] = '\0';
            char status[32] = {0};
            lbg_json_get_str(bstr, "status", status, sizeof(status));
            free(bstr);
            if (strcmp(status, "active") != 0 && strcmp(status, "inactive") != 0) {
                lbg_resp_error(resp, 400, "Invalid status");
                return;
            }
            void* st = arca_sqlite_prepare(g_lbg_db, "UPDATE users SET status = ? WHERE id = ?");
            arca_sqlite_bind_str(st, 1, status);
            arca_sqlite_bind_str(st, 2, uid);
            arca_sqlite_step(st);
            arca_sqlite_finalize(st);
            lbg_resp_json(resp, 200, "{\"status\":\"updated\"}");
            return;
        }
    }

    // DELETE /api/auth/users/:id
    if (strcmp(req->method, "DELETE") == 0 && strncmp(sub, "/users/", 7) == 0) {
        LbgUser u;
        int rc = lbg_auth_require_superadmin(req, &u);
        if (rc == -1) { lbg_resp_error(resp, 401, "Unauthorized"); return; }
        if (rc == -2) { lbg_resp_error(resp, 403, "Forbidden"); return; }
        const char* uid = sub + 7;
        void* st = arca_sqlite_prepare(g_lbg_db, "DELETE FROM users WHERE id = ?");
        arca_sqlite_bind_str(st, 1, uid);
        arca_sqlite_step(st);
        arca_sqlite_finalize(st);
        lbg_resp_json(resp, 200, "{\"status\":\"deleted\"}");
        return;
    }

    lbg_resp_error(resp, 404, "Auth route not found");
}
