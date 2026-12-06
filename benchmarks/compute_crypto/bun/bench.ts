function countPrimes(limit: number): number {
  if (limit < 2) return 0;
  let count = 1;
  for (let n = 3; n <= limit; n += 2) {
    let isP = true;
    for (let d = 3; d * d <= n; d += 2) {
      if (n % d === 0) {
        isP = false;
        break;
      }
    }
    if (isP) count++;
  }
  return count;
}

const payload = "A".repeat(1048576);
const t0 = performance.now();
let digest = "";
for (let i = 0; i < 100; i++) {
  const hasher = new Bun.CryptoHasher("sha256");
  hasher.update(payload);
  digest = hasher.digest("hex");
}
const sha_ms = Math.round(performance.now() - t0);

const t1 = performance.now();
const primes = countPrimes(200000);
const cpu_ms = Math.round(performance.now() - t1);

console.log(JSON.stringify({ sha_ms, cpu_ms, primes, sha256: digest }));
