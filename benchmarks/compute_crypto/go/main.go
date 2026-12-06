package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"time"
)

func countPrimes(limit int64) int64 {
	if limit < 2 {
		return 0
	}
	var count int64 = 1
	for n := int64(3); n <= limit; n += 2 {
		isP := true
		for d := int64(3); d*d <= n; d += 2 {
			if n%d == 0 {
				isP = false
				break
			}
		}
		if isP {
			count++
		}
	}
	return count
}

func main() {
	payload := bytes.Repeat([]byte("A"), 1048576)
	t0 := time.Now()
	var sum [32]byte
	for i := 0; i < 100; i++ {
		sum = sha256.Sum256(payload)
	}
	shaMs := time.Since(t0).Milliseconds()

	t1 := time.Now()
	primes := countPrimes(200000)
	cpuMs := time.Since(t1).Milliseconds()

	fmt.Printf("{\"sha_ms\":%d,\"cpu_ms\":%d,\"primes\":%d,\"sha256\":\"%s\"}\n",
		shaMs, cpuMs, primes, hex.EncodeToString(sum[:]))
}
