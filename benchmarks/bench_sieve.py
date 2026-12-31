# Benchmark 3: Sieve of Eratosthenes up to 200,000
import time

def sieve(limit):
    is_prime = [True] * (limit + 1)
    is_prime[0] = False
    is_prime[1] = False
    p = 2
    while p * p <= limit:
        if is_prime[p]:
            m = p * p
            while m <= limit:
                is_prime[m] = False
                m += p
        p += 1
    count = 0
    for i in range(limit + 1):
        if is_prime[i]:
            count += 1
    return count

t0 = time.perf_counter()
res = sieve(200_000)
t1 = time.perf_counter()
print(f"primes={res} time_ms={round((t1 - t0) * 1000.0, 2)}")
