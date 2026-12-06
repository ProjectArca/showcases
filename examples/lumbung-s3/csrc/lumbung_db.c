#include "lumbung_common.h"

void* g_lbg_db = NULL;
char g_lbg_storage_dir[512] = "./data";
char g_lbg_static_dir[512] = "./dist";
int64_t g_lbg_start_ms = 0;

int lbg_mkdir_p(const char* path) {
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

int lbg_db_init(const char* db_path) {
    // Create parent directory of db_path if needed
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", db_path);
    char* slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        lbg_mkdir_p(dir);
    }

    g_lbg_db = arca_sqlite_open(db_path);
    if (!g_lbg_db) return -1;

    arca_sqlite_exec(g_lbg_db, "PRAGMA journal_mode=WAL;");
    arca_sqlite_exec(g_lbg_db, "PRAGMA synchronous=NORMAL;");
    arca_sqlite_exec(g_lbg_db, "PRAGMA foreign_keys=ON;");

    const char* schema_sql =
        "CREATE TABLE IF NOT EXISTS users ("
        "  id TEXT PRIMARY KEY,"
        "  username TEXT NOT NULL UNIQUE,"
        "  email TEXT NOT NULL UNIQUE,"
        "  password_hash TEXT NOT NULL,"
        "  salt TEXT NOT NULL,"
        "  role TEXT DEFAULT 'user',"
        "  status TEXT DEFAULT 'active',"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP)"
        ");"
        "CREATE TABLE IF NOT EXISTS buckets ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL UNIQUE,"
        "  user_id TEXT,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP),"
        "  visibility TEXT DEFAULT 'private',"
        "  versioning TEXT DEFAULT 'disabled'"
        ");"
        "CREATE TABLE IF NOT EXISTS objects ("
        "  id TEXT PRIMARY KEY,"
        "  bucket_id TEXT NOT NULL REFERENCES buckets(id) ON DELETE CASCADE,"
        "  key TEXT NOT NULL,"
        "  size INTEGER NOT NULL,"
        "  content_type TEXT,"
        "  etag TEXT,"
        "  hash TEXT NOT NULL,"
        "  version_id TEXT,"
        "  is_latest INTEGER DEFAULT 1,"
        "  is_delete_marker INTEGER DEFAULT 0,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP),"
        "  UNIQUE(bucket_id, key, version_id)"
        ");"
        "CREATE TABLE IF NOT EXISTS object_metadata ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  object_id TEXT NOT NULL REFERENCES objects(id) ON DELETE CASCADE,"
        "  meta_key TEXT NOT NULL,"
        "  meta_value TEXT NOT NULL,"
        "  UNIQUE(object_id, meta_key)"
        ");"
        "CREATE TABLE IF NOT EXISTS object_tags ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  object_id TEXT NOT NULL REFERENCES objects(id) ON DELETE CASCADE,"
        "  tag_key TEXT NOT NULL,"
        "  tag_value TEXT NOT NULL,"
        "  UNIQUE(object_id, tag_key)"
        ");"
        "CREATE TABLE IF NOT EXISTS lifecycle_rules ("
        "  id TEXT PRIMARY KEY,"
        "  bucket_id TEXT NOT NULL REFERENCES buckets(id) ON DELETE CASCADE,"
        "  name TEXT NOT NULL,"
        "  prefix TEXT DEFAULT '',"
        "  status TEXT DEFAULT 'enabled',"
        "  expiration_days INTEGER,"
        "  noncurrent_expiration_days INTEGER,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP)"
        ");"
        "CREATE TABLE IF NOT EXISTS access_keys ("
        "  id TEXT PRIMARY KEY,"
        "  user_id TEXT,"
        "  access_key TEXT NOT NULL UNIQUE,"
        "  secret_key TEXT NOT NULL,"
        "  status TEXT DEFAULT 'active',"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP)"
        ");"
        "CREATE TABLE IF NOT EXISTS multipart_uploads ("
        "  id TEXT PRIMARY KEY,"
        "  bucket_id TEXT NOT NULL REFERENCES buckets(id) ON DELETE CASCADE,"
        "  key TEXT NOT NULL,"
        "  content_type TEXT,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP)"
        ");"
        "CREATE TABLE IF NOT EXISTS upload_parts ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  upload_id TEXT NOT NULL REFERENCES multipart_uploads(id) ON DELETE CASCADE,"
        "  part_number INTEGER NOT NULL,"
        "  etag TEXT NOT NULL,"
        "  size INTEGER NOT NULL,"
        "  hash TEXT NOT NULL,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP),"
        "  UNIQUE(upload_id, part_number)"
        ");"
        "CREATE TABLE IF NOT EXISTS shares ("
        "  id TEXT PRIMARY KEY,"
        "  object_id TEXT NOT NULL REFERENCES objects(id) ON DELETE CASCADE,"
        "  bucket_name TEXT NOT NULL,"
        "  key TEXT NOT NULL,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP),"
        "  expires_at TEXT"
        ");"
        "CREATE TABLE IF NOT EXISTS cors_rules ("
        "  id TEXT PRIMARY KEY,"
        "  bucket_id TEXT NOT NULL UNIQUE REFERENCES buckets(id) ON DELETE CASCADE,"
        "  allowed_origins TEXT NOT NULL,"
        "  allowed_methods TEXT NOT NULL,"
        "  allowed_headers TEXT DEFAULT '*',"
        "  max_age INTEGER DEFAULT 3600,"
        "  created_at TEXT DEFAULT (CURRENT_TIMESTAMP)"
        ");";

    if (arca_sqlite_exec(g_lbg_db, schema_sql) != 0) {
        return -1;
    }
    return 0;
}

int32_t lumbung_init_app(const char* db_path, const char* storage_dir, const char* static_dir) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    g_lbg_start_ms = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;

    const char* env_db = getenv("LUMBUNG_DB_PATH");
    if (env_db && env_db[0]) db_path = env_db;

    const char* env_st = getenv("LUMBUNG_STORAGE_DIR");
    if (env_st && env_st[0]) storage_dir = env_st;

    const char* env_static = getenv("LUMBUNG_STATIC_DIR");
    if (env_static && env_static[0]) static_dir = env_static;

    if (storage_dir && storage_dir[0]) {
        snprintf(g_lbg_storage_dir, sizeof(g_lbg_storage_dir), "%s", storage_dir);
    }
    if (static_dir && static_dir[0]) {
        snprintf(g_lbg_static_dir, sizeof(g_lbg_static_dir), "%s", static_dir);
    }

    char blobs_dir[600];
    snprintf(blobs_dir, sizeof(blobs_dir), "%s/blobs", g_lbg_storage_dir);
    lbg_mkdir_p(blobs_dir);

    char mp_dir[600];
    snprintf(mp_dir, sizeof(mp_dir), "%s/multipart", g_lbg_storage_dir);
    lbg_mkdir_p(mp_dir);

    return lbg_db_init(db_path);
}

int32_t lumbung_get_env_port(int32_t default_port) {
    const char* p = getenv("PORT");
    if (p && p[0]) {
        int v = atoi(p);
        if (v > 0 && v <= 65535) return (int32_t)v;
    }
    return default_port;
}

const char* lumbung_get_env_str(const char* name, const char* fallback) {
    const char* v = getenv(name);
    if (v && v[0]) return v;
    return fallback;
}
