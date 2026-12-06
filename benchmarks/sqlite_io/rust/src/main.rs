use rusqlite::Connection;
use std::time::Instant;

fn main() {
    let db_path = std::env::var("BENCH_DB").unwrap_or_else(|_| "/tmp/bench_rust.db".to_string());
    for s in ["", "-wal", "-shm"] {
        let _ = std::fs::remove_file(format!("{}{}", db_path, s));
    }
    let mut conn = Connection::open(&db_path).unwrap();
    conn.execute_batch("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; CREATE TABLE items (id INTEGER PRIMARY KEY, val TEXT NOT NULL);")
        .unwrap();

    let t0 = Instant::now();
    {
        let tx = conn.transaction().unwrap();
        {
            let mut ins = tx.prepare("INSERT INTO items (id, val) VALUES (?, ?)").unwrap();
            for i in 1..=50_000i64 {
                ins.execute(rusqlite::params![i, format!("value-{}", i)]).unwrap();
            }
        }
        tx.commit().unwrap();
    }
    let insert_ms = t0.elapsed().as_millis();

    let t1 = Instant::now();
    let mut sum_len: usize = 0;
    {
        let mut sel = conn.prepare("SELECT val FROM items WHERE id = ?").unwrap();
        for j in 1..=10_000i64 {
            let val: String = sel.query_row([((j * 5) % 50_000) + 1], |r| r.get(0)).unwrap();
            sum_len += val.len();
        }
    }
    let read_ms = t1.elapsed().as_millis();

    println!("{{\"insert_ms\":{},\"read_ms\":{},\"sum_len\":{}}}", insert_ms, read_ms, sum_len);
}
