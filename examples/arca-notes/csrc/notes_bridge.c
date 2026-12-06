#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int64_t arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(int64_t handle, const char* sql);
extern int64_t arca_sqlite_prepare(int64_t handle, const char* sql);
extern int32_t arca_sqlite_bind_i64(int64_t stmt_h, int32_t idx, int64_t val);
extern int32_t arca_sqlite_bind_str(int64_t stmt_h, int32_t idx, const char* text);
extern int32_t arca_sqlite_step(int64_t stmt_h);
extern int64_t arca_sqlite_col_i64(int64_t stmt_h, int32_t col);
extern const char* arca_sqlite_col_str(int64_t stmt_h, int32_t col);
extern void arca_sqlite_finalize(int64_t stmt_h);
extern int32_t arca_desk_ipc_register(const char* channel, void* handler);

static int64_t g_notes_db = 0;

static void ensure_notes_db(void) {
    if (g_notes_db == 0) {
        const char* p = getenv("ARCA_NOTES_DB");
        g_notes_db = arca_sqlite_open(p ? p : "/tmp/arca_notes.db");
        if (g_notes_db != 0) {
            arca_sqlite_exec(g_notes_db, "CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY AUTOINCREMENT, body TEXT NOT NULL);");
        }
    }
}

static const char* query_notes_json(void) {
    ensure_notes_db();
    static char resp[65536];
    size_t pos = 0;
    pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "[");
    int64_t sel = arca_sqlite_prepare(g_notes_db, "SELECT id, body FROM notes ORDER BY id DESC LIMIT 50;");
    int first = 1;
    if (sel) {
        while (arca_sqlite_step(sel) == 1 && pos + 512 < sizeof(resp)) {
            int64_t id = arca_sqlite_col_i64(sel, 0);
            const char* body = arca_sqlite_col_str(sel, 1);
            pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "%s{\"id\":%lld,\"note\":%s}", first ? "" : ",", (long long)id, body);
            first = 0;
        }
        arca_sqlite_finalize(sel);
    }
    snprintf(resp + pos, sizeof(resp) - pos, "]");
    return resp;
}

static const char* handle_save_note(const char* channel, const char* payload_json) {
    (void)channel;
    ensure_notes_db();
    int64_t ins = arca_sqlite_prepare(g_notes_db, "INSERT INTO notes (body) VALUES (?);");
    if (ins) {
        arca_sqlite_bind_str(ins, 1, payload_json ? payload_json : "{}");
        arca_sqlite_step(ins);
        arca_sqlite_finalize(ins);
    }
    return query_notes_json();
}

static const char* handle_list_notes(const char* channel, const char* payload_json) {
    (void)channel; (void)payload_json;
    return query_notes_json();
}

static const char* handle_delete_note(const char* channel, const char* payload_json) {
    (void)channel;
    ensure_notes_db();
    int64_t id = payload_json ? strtoll(payload_json, NULL, 10) : 0;
    if (id > 0) {
        int64_t del = arca_sqlite_prepare(g_notes_db, "DELETE FROM notes WHERE id = ?;");
        if (del) {
            arca_sqlite_bind_i64(del, 1, id);
            arca_sqlite_step(del);
            arca_sqlite_finalize(del);
        }
    }
    return query_notes_json();
}

int32_t notes_init_ipc(int64_t db_handle) {
    g_notes_db = db_handle;
    arca_desk_ipc_register("save_note", (void*)handle_save_note);
    arca_desk_ipc_register("list_notes", (void*)handle_list_notes);
    arca_desk_ipc_register("delete_note", (void*)handle_delete_note);
    return 0;
}

static void __attribute__((constructor)) notes_auto_register_ipc(void) {
    arca_desk_ipc_register("save_note", (void*)handle_save_note);
    arca_desk_ipc_register("list_notes", (void*)handle_list_notes);
    arca_desk_ipc_register("delete_note", (void*)handle_delete_note);
}
