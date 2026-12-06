#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
LIBS_DIR="${LIBS_DIR:-$ROOT_DIR/../libs}"

rm -f /tmp/arca_notes_ipc_test.db*

cat > /tmp/notes_ipc_harness.c <<'EOF'
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int64_t arca_sqlite_open(const char* path);
extern int32_t arca_sqlite_exec(int64_t handle, const char* sql);
extern void arca_sqlite_close(int64_t handle);
extern int32_t notes_init_ipc(int64_t db_handle);
extern const char* arca_desk_ipc_dispatch(const char* channel, const char* payload_json);

int main(void) {
    int64_t db = arca_sqlite_open("/tmp/arca_notes_ipc_test.db");
    assert(db != 0);
    assert(arca_sqlite_exec(db, "CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY AUTOINCREMENT, body TEXT NOT NULL);") == 0);
    notes_init_ipc(db);

    const char* r1 = arca_desk_ipc_dispatch("save_note", "{\"title\":\"Hello\",\"body\":\"Arca IPC\"}");
    printf("After save: %s\n", r1);
    assert(strstr(r1, "Arca IPC") != NULL);

    const char* r2 = arca_desk_ipc_dispatch("list_notes", "{}");
    printf("After list: %s\n", r2);
    assert(strstr(r2, "\"id\":1") != NULL);

    const char* r3 = arca_desk_ipc_dispatch("delete_note", "1");
    printf("After delete: %s\n", r3);
    assert(strcmp(r3, "[]") == 0);

    arca_sqlite_close(db);
    return 0;
}
EOF

cc -O2 -fno-strict-aliasing -fwrapv -fobjc-arc -DSQLITE_THREADSAFE=1 \
  /tmp/notes_ipc_harness.c \
  "$ROOT_DIR/examples/arca-notes/csrc/notes_bridge.c" \
  "$LIBS_DIR/arca-desk/csrc/desk_ipc.c" \
  "$LIBS_DIR/arca-desk/csrc/desk_macos.m" \
  "$LIBS_DIR/arca-sqlite/vendor/sqlite3.c" \
  "$LIBS_DIR/arca-sqlite/csrc/shim.c" \
  -I "$LIBS_DIR/arca-desk/csrc" -I "$LIBS_DIR/arca-sqlite/vendor" \
  -framework Cocoa -framework WebKit -lpthread -lm -o /tmp/notes_ipc_harness

/tmp/notes_ipc_harness
COUNT=$(sqlite3 /tmp/arca_notes_ipc_test.db "SELECT count(*) FROM notes;")
echo "SQLite notes count after delete: $COUNT"
if [ "$COUNT" != "0" ]; then
  echo "FAIL: expected 0 notes after delete"
  exit 1
fi
echo "PASS: arca-notes IPC round-trip (save -> list -> delete) verified!"
