# Benchmark 1: Tight integer loop (10,000,000 iterations)
import time

def run_loop(n):
    s = 0
    for i in range(n):
        s += i
    return s

t0 = time.perf_counter()
res = run_loop(10_000_000)
t1 = time.perf_counter()
print(f"loop_sum={res} time_ms={round((t1 - t0) * 1000.0, 2)}")
