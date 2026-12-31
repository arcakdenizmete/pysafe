# Benchmark 2: Recursive Fibonacci(32)
import time

def fib(n):
    if n <= 1:
        return n
    return fib(n - 1) + fib(n - 2)

t0 = time.perf_counter()
res = fib(32)
t1 = time.perf_counter()
print(f"fib(32)={res} time_ms={round((t1 - t0) * 1000.0, 2)}")
