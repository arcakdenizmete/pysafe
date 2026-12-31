# Comprehensive Python 3 syntax & semantics test suite
# Runs identically on both CPython 3 and PySafeVM!

# 1. Arithmetic, precedence, constant folding, bitwise
print(2 + 3 * 4, (2 + 3) * 4)
print(17 // 5, -17 // 5, 17 % 5, -17 % 5)
print(2 ** 10, pow(2, 10, 1000))
print((0xFF & 0x0F), (1 << 5), (64 >> 2), (~0), (5 ^ 3))
print(1_000_000 + 234_567)

# 2. Strings, slicing, f-strings, methods
s = "Hello, Python World!"
print(s[0], s[-1], s[7:13], s[::-1])
name = "PySafe"
ver = 1
print(f"Engine={name}, v={ver}, calc={2 + 2}")
print("  abc def  ".strip().upper().split())
print("-".join(["a", "b", "c"]))
print("banana".replace("a", "o"), "hello".startswith("he"), "hello".endswith("lo"))

# 3. Lists, tuples, dicts, comprehensions, unpacking
a, b = 10, 20
a, b = b, a
print(a, b)

nums = [x * x for x in range(10) if x % 2 == 0]
print(nums, len(nums), sum(nums), min(nums), max(nums))
nums.append(100)
nums.reverse()
print(nums)
nums.sort()
print(nums)

d = {"x": 1, "y": 2}
d["z"] = 3
print(d["x"], d.get("missing", 99), "y" in d, "w" not in d)
print(len(d), list(d.keys()), list(d.values()))
del d["y"]
print(len(d), "y" in d)

# 4. Control flow, chained comparisons, ternary, loops
def classify(n: int) -> str:
    if n < 0:
        return "neg"
    elif 0 <= n < 10:
        return "small"
    else:
        return "big"

print(classify(-5), classify(0), classify(7), classify(10))
print("yes" if 3 < 5 else "no")

total = 0
for i in range(20):
    if i % 2 == 0:
        continue
    if i > 15:
        break
    total += i
print("loop_total:", total)

# 5. Functions, defaults, *args, recursion, lambdas, map/filter/sorted
def greet(who, greeting="Hello"):
    return f"{greeting}, {who}!"

print(greet("World"))
print(greet("Python", "Hi"))

def add_all(*args):
    s = 0
    for x in args:
        s += x
    return s

print(add_all(1, 2, 3, 4, 5))

def fib(n):
    if n <= 1:
        return n
    return fib(n - 1) + fib(n - 2)

print("fib(15):", fib(15))

sq = lambda x: x * x
print(list(map(sq, [1, 2, 3, 4])))
print(list(filter(lambda x: x > 2, [1, 2, 3, 4, 5])))
print(sorted([3, 1, 4, 1, 5, 9], reverse=True))
print(sorted(["ccc", "a", "bb"], key=lambda s: len(s)))

# 6. enumerate & zip
pairs = []
for idx, val in enumerate(["x", "y", "z"], 1):
    pairs.append((idx, val))
print(pairs)
print(list(zip([1, 2, 3], ["a", "b", "c"])))

# 7. Classes & inheritance
class Animal:
    def __init__(self, name):
        self.name = name

    def speak(self):
        return f"{self.name} makes a sound"

class Dog(Animal):
    def speak(self):
        return f"{self.name} barks"

d1 = Dog("Rex")
a1 = Animal("Cat")
print(d1.speak(), a1.speak(), isinstance(d1, Dog), isinstance(d1, Animal))

# 8. Exceptions (try / except / raise / finally)
log = []
try:
    x = 1 // 0
except ZeroDivisionError:
    log.append("caught_div0")
finally:
    log.append("finally_ok")

try:
    raise ValueError("bad value")
except ValueError as e:
    log.append("caught_valerr")

print(log)

# 9. Builtin modules (math)
import math
from math import gcd
print(math.floor(3.9), math.ceil(3.1), int(math.sqrt(144)), gcd(48, 18))

# 10. GC stress test (allocate many temporary lists & strings)
def gc_stress():
    acc = 0
    for i in range(25000):
        tmp = [i, i + 1, i + 2]
        acc += tmp[1]
    return acc

print("gc_stress:", gc_stress())
print("ALL_TESTS_PASSED")
