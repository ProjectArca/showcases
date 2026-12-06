import { Database } from "bun:sqlite";
import { rmSync } from "node:fs";

const dbPath = process.env.BENCH_DB || "/tmp/bench_bun.db";
for (const suffix of ["", "-wal", "-shm"]) {
  try { rmSync(dbPath + suffix); } catch {}
}

const db = new Database(dbPath);
db.exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;");
db.exec("CREATE TABLE items (id INTEGER PRIMARY KEY, val TEXT NOT NULL);");

const ins = db.prepare("INSERT INTO items (id, val) VALUES (?, ?)");
const t0 = performance.now();
const insertMany = db.transaction(() => {
  for (let i = 1; i <= 50000; i++) {
    ins.run(i, "value-" + i);
  }
});
insertMany();
const insert_ms = Math.round(performance.now() - t0);

const sel = db.prepare("SELECT val FROM items WHERE id = ?");
const t1 = performance.now();
let sum_len = 0;
for (let j = 1; j <= 10000; j++) {
  const row = sel.get(((j * 5) % 50000) + 1) as { val: string } | null;
  if (row) sum_len += row.val.length;
}
const read_ms = Math.round(performance.now() - t1);

db.close();
console.log(JSON.stringify({ insert_ms, read_ms, sum_len }));
