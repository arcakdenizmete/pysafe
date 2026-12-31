# CPython 3.12-3.14 subtle syntax parity test
# Runs identically on both CPython 3.14 and PySafeVM!

# 1. Complex literals & arithmetic
z1 = 3 + 4j
z2 = 1 - 2j
print("complex:", z1.real, z1.imag, abs(z1), z1.conjugate(), z1 + z2, z1 * z2)

# 2. PEP 701 f-strings: debug =, !r/!s, nested same quotes, adjacent concat, octal escapes
x = 41
name = "PySafe"
d = {"key": "nested_ok"}
print("fdebug:", f"{x=}", f"{x + 1=}", f"{name!r}", f"{name!s}")
print("pep701:", f"{d["key"]}", "hello " f"{name}" "!")
print("octal:", "\101\102\103")

# 3. PEP 695 type alias statements
type PointAlias = tuple[int, int]
type Pair[T] = tuple[T, T]
print("type_alias_ok:", PointAlias is not None, Pair is not None)

# 4. Dynamic runtime default arguments
base = 10
def dyn_def(a, b=base + 5, acc=[]):
    acc.append(a + b)
    return list(acc)

print("dyn_def:", dyn_def(1), dyn_def(2))

# 5. Slice assignment, extended slice assignment, slice(), del slice, del attr
arr = [0, 1, 2, 3, 4, 5]
arr[1:3] = [10, 20, 30]
print("slice_set:", arr)
del arr[1:3]
print("slice_del:", arr)
print("slice_obj:", arr[slice(0, 5, 2)])

class Holder:
    def __init__(self):
        self.a = 1
        self.b = 2

h = Holder()
del h.a
print("del_attr:", hasattr(h, "a"), hasattr(h, "b"))

# 6. Full PEP 634 match/case: AS, starred sequence, **rest mapping, dotted value, class kwargs
class Color:
    RED = 1
    BLUE = 2

class Pt:
    def __init__(self, x, y):
        self.x = x
        self.y = y

def match_all(v):
    match v:
        case Color.RED:
            return "red"
        case (10 | 20) as num:
            return f"as:{num}"
        case [head, *tail] if len(tail) > 1:
            return f"star:{head}:{tail}"
        case {"k": val, **rest}:
            return f"map:{val}:{sorted(rest.keys())}"
        case Pt(x=px, y=py) if px == py:
            return f"diag:{px}"
        case _:
            return "none"

print("pep634:",
      match_all(Color.RED),
      match_all(20),
      match_all([1, 2, 3, 4]),
      match_all({"k": 7, "a": 1, "b": 2}),
      match_all(Pt(5, 5)))

# 7. Unpacking in return, set, dict, walrus in comprehensions, semicolons, Ellipsis
def ret_unpack():
    return 1, *[2, 3], 4

print("ret_unpack:", ret_unpack())
sA = {1, 2}
sB = {3, 4}
print("set_unpack:", sorted({*sA, 99, *sB}))
dA = {"a": 1}
dB = {"b": 2}
print("dict_unpack:", {**dA, "c": 3, **dB})
print("walrus_comp:", [y for n in [1, 2, 3, 4] if (y := n * n) > 4])

u = 3; v = 4; print("semicolon:", u * u + v * v, ... is Ellipsis)
print("CPYTHON_PARITY_ALL_OK")
