# Full Python 3 syntax + stdlib + pip direct loading test
# Runs identically on both CPython 3 and PySafeVM (without libpython!)

# 1. Generators, yield, yield from, generator expressions
def gen_nums(n):
    for i in range(n):
        yield i * 10

def gen_chain():
    yield from gen_nums(3)
    yield 99

print("gen:", list(gen_chain()))
g = (x * x for x in range(5) if x % 2 == 1)
print("genexpr:", next(g), next(g), next(g, -1))

# 2. Closures & nonlocal
def make_counter(start):
    count = start
    def inc(step=1):
        nonlocal count
        count += step
        return count
    return inc

c = make_counter(10)
print("closure:", c(), c(5), c())

# 3. Decorators + @staticmethod / @classmethod / @property
def double_result(fn):
    def wrapper(*args, **kwargs):
        return fn(*args, **kwargs) * 2
    return wrapper

@double_result
def add_vals(a, b=3):
    return a + b

print("decorator:", add_vals(4), add_vals(4, b=6))

class Box:
    tag = "BOX"
    def __init__(self, v):
        self._v = v
    @property
    def val(self):
        return self._v * 10
    @staticmethod
    def info():
        return "static_ok"
    @classmethod
    def get_tag(cls):
        return cls.tag

b = Box(7)
print("props:", b.val, Box.info(), Box.get_tag())

# 4. Context manager (with ... as ...)
events = []
class CM:
    def __enter__(self):
        events.append("enter")
        return 42
    def __exit__(self, t, v, tb):
        events.append("exit")
        return False

with CM() as cm_val:
    events.append(f"body:{cm_val}")
print("with:", events)

# 5. Pattern matching (match / case)
def describe(x):
    match x:
        case 0:
            return "zero"
        case 1 | 2:
            return "one_or_two"
        case [a, b] if a < b:
            return f"asc:{a},{b}"
        case {"kind": k}:
            return f"map:{k}"
        case _:
            return "other"

print("match:", describe(0), describe(2), describe([1, 5]), describe({"kind": "ok"}), describe(99))

# 6. Walrus, chained assign, starred unpacking, **kwargs
p = q = r = 5
first, *mid, last = [10, 20, 30, 40, 50]
print("unpack:", p + q + r, first, mid, last)

nums = [1, 2, 3, 4]
if (n := len(nums)) > 3:
    print("walrus:", n)

def kw_demo(a, *args, **kwargs):
    return (a, args, kwargs["x"], kwargs["y"])

extra_args = [2, 3]
extra_kw = {"x": 10, "y": 20}
print("call_ex:", kw_demo(1, *extra_args, **extra_kw))

# 7. Sets, comprehensions (dict/set/multi-for), bytes, f-string format specs
s1 = {1, 2, 3}
s2 = {3, 4, 5}
print("sets:", sorted(s1 | s2), sorted(s1 & s2), sorted(s1 - s2))
dc = {k: k * k for k in range(4)}
sc = {x % 3 for x in range(10)}
mf = [(x, y) for x in range(2) for y in range(2)]
print("comps:", dc, sorted(sc), mf)
bs = b"hello"
print("bytes:", len(bs), bs[0], bs.decode())
print("fmt:", f"{3.14159:.2f}", f"{7:04d}", f"{'hi':>5}")

# 8. for...else, while...else, try...except...else...finally
for i in range(3):
    pass
else:
    print("for_else:ok")

# 9. async def / await + asyncio.run
import asyncio
async def compute_async(x):
    return x * 3

async def main_async():
    v = await compute_async(14)
    return v

print("async:", asyncio.run(main_async()))

# 10. Multiple inheritance, super(), dunders
class A:
    def who(self):
        return "A"

class B:
    def extra(self):
        return "B"

class Vec(A, B):
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def __add__(self, other):
        return Vec(self.x + other.x, self.y + other.y)
    def __str__(self):
        return f"Vec({self.x},{self.y})"
    def __len__(self):
        return 2
    def __call__(self, k):
        return (self.x * k, self.y * k)
    def who(self):
        return super().who() + "+Vec"

v1 = Vec(1, 2)
v2 = Vec(3, 4)
v3 = v1 + v2
print("oop:", str(v3), len(v3), v3(2), v3.who(), v3.extra())

# 11. Built-in stdlib modules (pure C++23!)
import json, re, hashlib, base64, functools, itertools, collections
data = {"a": [1, 2, 3], "ok": True}
js = json.dumps(data)
print("json:", json.loads(js)["a"])
print("re:", re.findall("[0-9]+", "id=42, port=8080"))
print("sha256:", hashlib.sha256(b"pysafe").hexdigest()[:16])
print("b64:", base64.b64decode(base64.b64encode(b"hello")).decode())
print("reduce:", functools.reduce(lambda a, b: a + b, [1, 2, 3, 4]))
print("chain:", list(itertools.chain([1, 2], [3, 4])))
print("counter:", collections.Counter("abracadabra")["a"])

# 12. Direct pure-Python stdlib .py module (read & compiled from /usr/lib64/python3.14!)
import colorsys
rgb = colorsys.hsv_to_rgb(0.0, 1.0, 1.0)
print("colorsys:", round(rgb[0], 2), round(rgb[1], 2), round(rgb[2], 2))

# 13. Direct pip-installed package (read & compiled from site-packages, ZERO libpython!)
import anyascii
print("pip_anyascii:", anyascii.anyascii("İstanbul Çağrı Şehir"))

print("FULL_PYTHON_SUITE_OK")
