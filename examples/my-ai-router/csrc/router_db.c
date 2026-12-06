#include "router_common.h"

void* g_rtr_db = NULL;
char g_rtr_db_path[512] = "./data/myairouter.db";
char g_rtr_static_dir[512] = "./web/dist";
int64_t g_rtr_start_ms = 0;

static int rtr_mkdir_p(const char* path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

int64_t rtr_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

void rtr_now_iso(char* out, size_t out_sz) {
    time_t now = time(NULL);
    struct tm tm_utc;
    gmtime_r(&now, &tm_utc);
    strftime(out, out_sz, "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
}

void rtr_uuid_v4(char* out, size_t out_sz) {
    uint8_t b[16];
    arca_csprng_bytes(b, sizeof(b));
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    snprintf(out, out_sz,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

bool rtr_json_get_str(const char* json, const char* key, char* out, size_t out_sz) {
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

bool rtr_json_get_i64(const char* json, const char* key, int64_t* out) {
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

bool rtr_json_get_bool(const char* json, const char* key, bool* out) {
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
            if (strncmp(after, "true", 4) == 0) { *out = true; return true; }
            if (strncmp(after, "false", 5) == 0) { *out = false; return true; }
            return false;
        }
        p = strstr(p + 1, pat);
    }
    return false;
}

bool rtr_query_get(const char* query, const char* key, char* out, size_t out_sz) {
    if (!query || !key || !out || out_sz == 0) return false;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char* p = query;
    while (*p) {
        const char* amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len >= klen && strncmp(p, key, klen) == 0 && (seg_len == klen || p[klen] == '=')) {
            if (seg_len == klen) { out[0] = '\0'; return true; }
            size_t vlen = seg_len - klen - 1;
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

int rtr_db_init(const char* db_path) {
    snprintf(g_rtr_db_path, sizeof(g_rtr_db_path), "%s", db_path);
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", db_path);
    char* slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        rtr_mkdir_p(dir);
    }

    g_rtr_db = arca_sqlite_open(db_path);
    if (!g_rtr_db) return -1;

    arca_sqlite_exec(g_rtr_db, "PRAGMA journal_mode=WAL;");
    arca_sqlite_exec(g_rtr_db, "PRAGMA synchronous=NORMAL;");
    arca_sqlite_exec(g_rtr_db, "PRAGMA foreign_keys=ON;");

    const char* schema_sql =
        "CREATE TABLE IF NOT EXISTS settings (id INTEGER PRIMARY KEY CHECK (id = 1), data TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS providerConnections ("
        "  id TEXT PRIMARY KEY, provider TEXT NOT NULL, authType TEXT NOT NULL, name TEXT, email TEXT,"
        "  priority INTEGER DEFAULT 1, isActive INTEGER DEFAULT 1, data TEXT NOT NULL, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS apiKeys ("
        "  id TEXT PRIMARY KEY, key TEXT UNIQUE NOT NULL, name TEXT, machineId TEXT, scope TEXT, isActive INTEGER DEFAULT 1, createdAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS providerNodes ("
        "  id TEXT PRIMARY KEY, type TEXT NOT NULL, name TEXT NOT NULL, data TEXT NOT NULL, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS combos ("
        "  id TEXT PRIMARY KEY, name TEXT UNIQUE NOT NULL, kind TEXT, models TEXT NOT NULL, policy TEXT, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS kv ("
        "  scope TEXT NOT NULL, key TEXT NOT NULL, value TEXT NOT NULL, PRIMARY KEY (scope, key)"
        ");"
        "CREATE TABLE IF NOT EXISTS usageHistory ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp TEXT NOT NULL, provider TEXT, model TEXT, connectionId TEXT,"
        "  apiKey TEXT, endpoint TEXT, promptTokens INTEGER DEFAULT 0, completionTokens INTEGER DEFAULT 0, cachedTokens INTEGER DEFAULT 0,"
        "  cost REAL DEFAULT 0, status TEXT, tokens TEXT, meta TEXT"
        ");"
        "CREATE TABLE IF NOT EXISTS usageDaily (dateKey TEXT PRIMARY KEY, data TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS traces ("
        "  id TEXT PRIMARY KEY, timestamp TEXT NOT NULL, status TEXT DEFAULT 'ok', provider TEXT, model TEXT,"
        "  route TEXT DEFAULT 'direct', node TEXT, routeNodes TEXT, attempt INTEGER DEFAULT 1, totalAttempts INTEGER DEFAULT 1,"
        "  latencyMs INTEGER DEFAULT 0, ttfbMs INTEGER DEFAULT 0, inputTokens INTEGER DEFAULT 0, outputTokens INTEGER DEFAULT 0,"
        "  cachedTokens INTEGER DEFAULT 0, compression INTEGER DEFAULT 0, cache TEXT DEFAULT 'bypass', cost REAL DEFAULT 0,"
        "  isStream INTEGER DEFAULT 0, retryCount INTEGER DEFAULT 0, fallbackCount INTEGER DEFAULT 0, targetAttempts TEXT,"
        "  pipeline TEXT, requestMeta TEXT, responseMeta TEXT, errorCode INTEGER, errorMessage TEXT, request TEXT, response TEXT"
        ");"
        "CREATE TABLE IF NOT EXISTS models ("
        "  id TEXT PRIMARY KEY, name TEXT NOT NULL, primary_provider TEXT NOT NULL, fallback_provider TEXT, fallback_model TEXT,"
        "  compression_enabled INTEGER DEFAULT 0, compression_strategy TEXT DEFAULT 'balanced', compression_trigger TEXT DEFAULT 'threshold',"
        "  compression_threshold INTEGER DEFAULT 64000, preserve_recent_messages INTEGER DEFAULT 20, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS chatSessions ("
        "  id TEXT PRIMARY KEY, title TEXT NOT NULL, model TEXT, systemPrompt TEXT, messageCount INTEGER DEFAULT 0,"
        "  filePath TEXT, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS proxyRoutes ("
        "  id TEXT PRIMARY KEY, name TEXT NOT NULL, scheme TEXT NOT NULL DEFAULT 'http', host TEXT NOT NULL, port INTEGER NOT NULL,"
        "  username TEXT, password TEXT, isEnabled INTEGER DEFAULT 1, createdAt TEXT NOT NULL, updatedAt TEXT NOT NULL"
        ");";

    if (arca_sqlite_exec(g_rtr_db, schema_sql) != 0) return -1;

    void* st = arca_sqlite_prepare(g_rtr_db, "SELECT count(*) FROM settings WHERE id = 1");
    int64_t cnt = 0;
    if (arca_sqlite_step(st) == 1) cnt = arca_sqlite_col_i64(st, 0);
    arca_sqlite_finalize(st);
    if (cnt == 0) {
        arca_sqlite_exec(g_rtr_db,
            "INSERT INTO settings (id, data) VALUES (1, "
            "'{\"requireLogin\":false,\"optimizerEnabled\":false,\"optimizationEngine\":\"auto\","
            "\"optimizationProfile\":\"balanced\",\"traceStorageMode\":\"summary\",\"maxTraceRecords\":500}')");
    }
    return 0;
}

int32_t router_init_app(const char* db_path, const char* static_dir) {
    g_rtr_start_ms = rtr_now_ms();
    const char* env_db = getenv("MYAIROUTER_DB_PATH");
    if (env_db && env_db[0]) db_path = env_db;
    const char* env_st = getenv("MYAIROUTER_STATIC_DIR");
    if (env_st && env_st[0]) static_dir = env_st;
    if (static_dir && static_dir[0]) {
        snprintf(g_rtr_static_dir, sizeof(g_rtr_static_dir), "%s", static_dir);
    }
    return rtr_db_init(db_path);
}
