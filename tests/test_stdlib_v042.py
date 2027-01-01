import collections
import collections.abc as cabc
import contextlib
import dataclasses
import datetime
import difflib
import gzip
import hmac
import html
import numbers
import operator
import os
import pathlib
import queue
import re
import secrets
import sys
import tempfile
import urllib.parse as up

# 1. Bare raise preserves original exception type & message + return-in-try safety
def ret_in_try(x):
    try:
        return x * 2
    except ValueError:
        return -1

assert ret_in_try(21) == 42

try:
    try:
        raise ValueError("original_error_detail")
    except ValueError:
        raise
except ValueError as e:
    print("bare_raise:", str(e))

# 2. operator dunder aliases & helpers
d = {"k": 1}
operator.__setitem__(d, "k", 99)
print(
    "operator:",
    operator.__add__(3, 4),
    operator.__sub__(10, 3),
    operator.__mul__(6, 7),
    operator.__truediv__(7, 2),
    operator.__floordiv__(7, 2),
    operator.__mod__(10, 3),
    operator.__pow__(2, 5),
    operator.__neg__(5),
    operator.__pos__(5),
    operator.__abs__(-9),
    operator.__inv__(0),
    operator.__invert__(0),
    operator.__and__(6, 3),
    operator.__or__(4, 1),
    operator.__xor__(6, 3),
    operator.__lshift__(1, 4),
    operator.__rshift__(16, 2),
    operator.__eq__(3, 3),
    operator.__ne__(3, 4),
    operator.__lt__(1, 2),
    operator.__le__(2, 2),
    operator.__gt__(3, 2),
    operator.__ge__(3, 3),
    operator.__not__(False),
    operator.__getitem__(d, "k"),
    operator.__index__(7),
    operator.__concat__("ab", "cd"),
    operator.concat([1], [2]),
    operator.contains([1, 2, 3], 2),
    operator.length_hint([10, 20, 30]),
)

# 3. numbers ABCs
print(
    "numbers:",
    isinstance(42, numbers.Integral),
    isinstance(True, numbers.Integral),
    isinstance(42, numbers.Rational),
    isinstance(3.14, numbers.Real),
    isinstance(3.14, numbers.Integral),
    isinstance(1 + 2j, numbers.Complex),
    isinstance(1 + 2j, numbers.Real),
    isinstance(1 + 2j, numbers.Number),
    isinstance("x", numbers.Number),
    issubclass(int, numbers.Integral),
    issubclass(float, numbers.Real),
)

# 4. collections.abc & collections
for name in [
    "Iterable", "Iterator", "Sequence", "MutableSequence", "Mapping",
    "MutableMapping", "Set", "MutableSet", "Callable", "Hashable",
    "Sized", "Container", "Generator", "Coroutine", "AsyncIterable",
    "AsyncIterator", "Awaitable", "Buffer",
]:
    assert hasattr(cabc, name), name

print(
    "cabc:",
    isinstance([1, 2], cabc.Sequence),
    isinstance([1, 2], cabc.MutableSequence),
    isinstance((1, 2), cabc.Sequence),
    isinstance((1, 2), cabc.MutableSequence),
    isinstance({"a": 1}, cabc.Mapping),
    isinstance({"a": 1}, cabc.MutableMapping),
    isinstance({1, 2}, cabc.Set),
    isinstance({1, 2}, cabc.MutableSet),
    isinstance(len, cabc.Callable),
    isinstance(42, cabc.Hashable),
    isinstance([1], cabc.Hashable),
    isinstance("hi", cabc.Sized),
    isinstance("hi", cabc.Container),
    isinstance("hi", cabc.Iterable),
    isinstance(b"xy", cabc.Buffer),
)

dq = collections.deque([1, 2, 3], maxlen=3)
dq.append(4)
dq.appendleft(0)
PT = collections.namedtuple("PT", "x y")
cm = collections.ChainMap({"a": 1}, {"a": 2, "b": 3})
print("collections:", list(dq), PT(3, 4).x, PT(3, 4).y, cm["a"], cm["b"])

# 5. pathlib
p = pathlib.Path("/tmp/alpha/beta.tar.gz")
print(
    "pathlib_pure:",
    str(p),
    p.name,
    p.stem,
    p.suffix,
    p.suffixes,
    str(p.parent),
    str(p.with_suffix(".zip")),
    str(p.with_name("gamma.txt")),
    str(p.relative_to("/tmp")),
    p.match("alpha/*.gz"),
)

td = pathlib.Path(tempfile.mkdtemp(prefix="pysafe_pathlib_"))
sub = td / "sub"
sub.mkdir()
f = sub / "hello.txt"
f.write_text("pysafe_path_ok")
fb = sub / "bin.dat"
fb.write_bytes(b"abc123")
print(
    "pathlib_fs:",
    sub.is_dir(),
    f.is_file(),
    f.exists(),
    f.read_text(),
    fb.read_bytes(),
    len(list(sub.glob("*.txt"))),
)
f.unlink()
fb.unlink()
sub.rmdir()
td.rmdir()

# 6. dataclasses
@dataclasses.dataclass(order=True)
class Item:
    name: str
    qty: int = 1
    tags: list = dataclasses.field(default_factory=list)

    def __post_init__(self):
        self.total_tag_len = len(self.tags)

a = Item("apple", 2, ["fruit"])
b = Item("banana", 1)
print(
    "dataclass:",
    repr(a),
    dataclasses.asdict(a),
    dataclasses.astuple(a),
    dataclasses.is_dataclass(a),
    dataclasses.is_dataclass(Item),
    len(dataclasses.fields(Item)),
    a < b,
    a.total_tag_len,
    dataclasses.MISSING is dataclasses.MISSING,
)

# 7. urllib.parse
u = up.urlparse("https://example.com:8443/a/b?x=1&y=two#sec")
print(
    "urllib:",
    u.scheme,
    u.netloc,
    u.hostname,
    u.port,
    u.path,
    u.query,
    u.fragment,
    up.quote("a b/c"),
    up.unquote("a%20b%2Fc"),
    up.urlencode([("k", "v 1"), ("z", "2")]),
    up.urljoin("https://example.com/dir/page.html", "../other.html"),
)

# 8. contextlib
ev = []

@contextlib.contextmanager
def trace(label):
    ev.append("enter:" + label)
    yield label.upper()
    ev.append("exit:" + label)

with trace("t1") as val:
    ev.append("body:" + val)

with contextlib.suppress(ValueError, KeyError):
    raise ValueError("ignored")

with contextlib.nullcontext("nc_val") as nv:
    ev.append(nv)

with contextlib.ExitStack() as stack:
    stack.callback(lambda: ev.append("cb1"))
    stack.callback(lambda: ev.append("cb2"))

print("contextlib:", ev)

# 9. Phase 2 stdlib & VM parity (sys.modules, __new__, class scoping, re.compile, datetime, hmac, html, queue, difflib, gzip, secrets)
g_val = "global_ok"

class ScopeCheck:
    captured = g_val
    def g_val(self):
        return "method_ok"

class CustomNew:
    def __new__(cls, x):
        obj = object.__new__(cls)
        obj.val = x * 10
        return obj

rx = re.compile(r"[a-z]+")
tdelta = datetime.timedelta(days=2, seconds=30)
q = queue.Queue()
q.put("q1")
print(
    "phase2:",
    "pathlib" in sys.modules,
    "dataclasses" in sys.modules,
    ScopeCheck.captured,
    ScopeCheck().g_val(),
    CustomNew(7).val,
    rx.fullmatch("hello") is not None,
    tdelta.days,
    tdelta.seconds,
    hmac.compare_digest("abc", "abc"),
    html.escape("<b>&</b>"),
    q.get(),
    len(secrets.token_hex(8)),
    "ab".zfill(5),
    "prefix_x".removeprefix("prefix_"),
    "x_suffix".removesuffix("_suffix"),
)
