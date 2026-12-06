package main

import (
	"database/sql"
	"fmt"
	"os"
	"strconv"
	"time"

	_ "github.com/mattn/go-sqlite3"
)

func main() {
	dbPath := os.Getenv("BENCH_DB")
	if dbPath == "" {
		dbPath = "/tmp/bench_go.db"
	}
	for _, s := range []string{"", "-wal", "-shm"} {
		_ = os.Remove(dbPath + s)
	}
	db, err := sql.Open("sqlite3", dbPath)
	if err != nil {
		panic(err)
	}
	defer db.Close()
	_, _ = db.Exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;")
	_, _ = db.Exec("CREATE TABLE items (id INTEGER PRIMARY KEY, val TEXT NOT NULL);")

	t0 := time.Now()
	tx, _ := db.Begin()
	ins, _ := tx.Prepare("INSERT INTO items (id, val) VALUES (?, ?)")
	for i := 1; i <= 50000; i++ {
		_, _ = ins.Exec(i, "value-"+strconv.Itoa(i))
	}
	_ = ins.Close()
	_ = tx.Commit()
	insertMs := time.Since(t0).Milliseconds()

	t1 := time.Now()
	sel, _ := db.Prepare("SELECT val FROM items WHERE id = ?")
	sumLen := 0
	for j := 1; j <= 10000; j++ {
		var val string
		_ = sel.QueryRow((j*5)%50000+1).Scan(&val)
		sumLen += len(val)
	}
	_ = sel.Close()
	readMs := time.Since(t1).Milliseconds()

	fmt.Printf("{\"insert_ms\":%d,\"read_ms\":%d,\"sum_len\":%d}\n", insertMs, readMs, sumLen)
}
