# Benchmark 4: Floating-point Mandelbrot set calculation
import time

def mandelbrot(size):
    count = 0
    inv = 2.0 / size
    for y in range(size):
        ci = y * inv - 1.0
        for x in range(size):
            cr = x * inv - 1.5
            zr = 0.0
            zi = 0.0
            escaped = False
            for _ in range(50):
                tr = zr * zr - zi * zi + cr
                ti = 2.0 * zr * zi + ci
                zr = tr
                zi = ti
                if zr * zr + zi * zi > 4.0:
                    escaped = True
                    break
            if not escaped:
                count += 1
    return count

t0 = time.perf_counter()
res = mandelbrot(300)
t1 = time.perf_counter()
print(f"mandelbrot={res} time_ms={round((t1 - t0) * 1000.0, 2)}")
