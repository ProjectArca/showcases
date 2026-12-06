use sha2::{Digest, Sha256};
use std::time::Instant;

fn count_primes(limit: i64) -> i64 {
    if limit < 2 {
        return 0;
    }
    let mut count = 1;
    let mut n = 3;
    while n <= limit {
        let mut is_p = true;
        let mut d = 3;
        while d * d <= n {
            if n % d == 0 {
                is_p = false;
                break;
            }
            d += 2;
        }
        if is_p {
            count += 1;
        }
        n += 2;
    }
    count
}

fn main() {
    let payload = vec![b'A'; 1048576];
    let t0 = Instant::now();
    let mut digest = String::new();
    for _ in 0..100 {
        let mut hasher = Sha256::new();
        hasher.update(&payload);
        let res = hasher.finalize();
        digest = res.iter().map(|b| format!("{:02x}", b)).collect();
    }
    let sha_ms = t0.elapsed().as_millis();

    let t1 = Instant::now();
    let primes = count_primes(200_000);
    let cpu_ms = t1.elapsed().as_millis();

    println!(
        "{{\"sha_ms\":{},\"cpu_ms\":{},\"primes\":{},\"sha256\":\"{}\"}}",
        sha_ms, cpu_ms, primes, digest
    );
}
