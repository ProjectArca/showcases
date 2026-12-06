#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int64_t arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(int64_t handle, const char* sql);
extern int64_t arca_sqlite_prepare(int64_t handle, const char* sql);
extern int32_t arca_sqlite_bind_str(int64_t stmt_h, int32_t idx, const char* text);
extern int32_t arca_sqlite_step(int64_t stmt_h);
extern const char* arca_sqlite_col_str(int64_t stmt_h, int32_t col);
extern void arca_sqlite_finalize(int64_t stmt_h);
extern int32_t arca_desk_ipc_register(const char* channel, void* handler);

static int64_t g_notes_db = 0;

static const char* handle_save_note(const char* channel, const char* payload_json) {
    (void)channel;
    static char resp[65536];
    int64_t ins = arca_sqlite_prepare(g_notes_db, "INSERT INTO notes (body) VALUES (?);");
    if (ins) {
        arca_sqlite_bind_str(ins, 1, payload_json ? payload_json : "");
        arca_sqlite_step(ins);
        arca_sqlite_finalize(ins);
    }

    size_t pos = 0;
    pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "[");
    int64_t sel = arca_sqlite_prepare(g_notes_db, "SELECT body FROM notes ORDER BY id DESC LIMIT 20;");
    int first = 1;
    if (sel) {
        while (arca_sqlite_step(sel) == 1 && pos + 512 < sizeof(resp)) {
            const char* body = arca_sqlite_col_str(sel, 0);
            pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos, "%s%s", first ? "" : ",", body);
            first = 0;
        }
        arca_sqlite_finalize(sel);
    }
    snprintf(resp + pos, sizeof(resp) - pos, "]");
    return resp;
}

int32_t notes_init_ipc(int64_t db_handle) {
    g_notes_db = db_handle;
    arca_desk_ipc_register("save_note", (void*)handle_save_note);
    return 0;
}
