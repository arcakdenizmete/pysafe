// Pure-Python stdlib modules embedded into the pysafe binary.
// These replace CPython stdlib sources that depend on object-model features
// PySafeVM does not (yet) provide, while exposing the same public API.
#include "vm.hpp"

#include <array>
#include <string_view>

namespace pysafe {

namespace {

constexpr const char* kOperatorSrc = R"PYSRC(
_abs = abs
_pow = pow
_len = len

__all__ = ['abs', 'add', 'and_', 'attrgetter', 'concat', 'contains', 'countOf', 'delitem',
           'eq', 'floordiv', 'ge', 'getitem', 'gt', 'iadd', 'iand', 'iconcat', 'ifloordiv',
           'ilshift', 'imatmul', 'imod', 'imul', 'index', 'indexOf', 'inv', 'invert', 'ior',
           'ipow', 'irshift', 'is_', 'is_not', 'isub', 'itemgetter', 'itruediv', 'ixor',
           'le', 'length_hint', 'lshift', 'lt', 'matmul', 'methodcaller', 'mod', 'mul', 'ne',
           'neg', 'not_', 'or_', 'pos', 'pow', 'rshift', 'setitem', 'sub', 'truediv', 'truth',
           'xor', 'call', 'is_none', 'is_not_none']

def lt(a, b): return a < b
def le(a, b): return a <= b
def eq(a, b): return a == b
def ne(a, b): return a != b
def ge(a, b): return a >= b
def gt(a, b): return a > b
def not_(a): return not a
def truth(a): return True if a else False
def is_(a, b): return a is b
def is_not(a, b): return a is not b
def is_none(a): return a is None
def is_not_none(a): return a is not None
def abs(a): return _abs(a)
def add(a, b): return a + b
def and_(a, b): return a & b
def floordiv(a, b): return a // b
def index(a):
    if isinstance(a, int):
        return int(a)
    if hasattr(a, '__index__'):
        return a.__index__()
    raise TypeError("'" + type(a).__name__ + "' object cannot be interpreted as an integer")
def inv(a): return ~a
def invert(a): return ~a
def lshift(a, b): return a << b
def mod(a, b): return a % b
def mul(a, b): return a * b
def matmul(a, b): return a @ b
def neg(a): return -a
def or_(a, b): return a | b
def pos(a): return +a
def pow(a, b): return a ** b
def rshift(a, b): return a >> b
def sub(a, b): return a - b
def truediv(a, b): return a / b
def xor(a, b): return a ^ b
def concat(a, b):
    if not hasattr(a, '__getitem__'):
        raise TypeError("'" + type(a).__name__ + "' object can't be concatenated")
    return a + b
def contains(a, b): return b in a
def countOf(a, b):
    n = 0
    for x in a:
        if x == b:
            n += 1
    return n
def delitem(a, b):
    del a[b]
def getitem(a, b): return a[b]
def indexOf(a, b):
    i = 0
    for x in a:
        if x == b:
            return i
        i += 1
    raise ValueError('sequence.index(x): x not in sequence')
def setitem(a, b, c):
    a[b] = c
def call(obj, *args, **kwargs): return obj(*args, **kwargs)
def length_hint(obj, default=0):
    try:
        return _len(obj)
    except TypeError:
        pass
    if hasattr(obj, '__length_hint__'):
        v = obj.__length_hint__()
        if v is NotImplemented:
            return default
        return v
    return default

def itemgetter(*items):
    if _len(items) == 0:
        raise TypeError('itemgetter expected 1 argument, got 0')
    if _len(items) == 1:
        item = items[0]
        def _g1(obj): return obj[item]
        return _g1
    def _gn(obj): return tuple([obj[i] for i in items])
    return _gn

def _resolve_attr(obj, name):
    for part in name.split('.'):
        obj = getattr(obj, part)
    return obj

def attrgetter(*attrs):
    if _len(attrs) == 0:
        raise TypeError('attrgetter expected 1 argument, got 0')
    if _len(attrs) == 1:
        name = attrs[0]
        def _a1(obj): return _resolve_attr(obj, name)
        return _a1
    def _an(obj): return tuple([_resolve_attr(obj, n) for n in attrs])
    return _an

def methodcaller(name, *args, **kwargs):
    def _mc(obj): return getattr(obj, name)(*args, **kwargs)
    return _mc

def iadd(a, b):
    a += b
    return a
def iand(a, b):
    a &= b
    return a
def iconcat(a, b):
    a += b
    return a
def ifloordiv(a, b):
    a //= b
    return a
def ilshift(a, b):
    a <<= b
    return a
def imod(a, b):
    a %= b
    return a
def imul(a, b):
    a *= b
    return a
def imatmul(a, b):
    a @= b
    return a
def ior(a, b):
    a |= b
    return a
def ipow(a, b):
    a **= b
    return a
def irshift(a, b):
    a >>= b
    return a
def isub(a, b):
    a -= b
    return a
def itruediv(a, b):
    a /= b
    return a
def ixor(a, b):
    a ^= b
    return a

__lt__ = lt
__le__ = le
__eq__ = eq
__ne__ = ne
__ge__ = ge
__gt__ = gt
__not__ = not_
__abs__ = abs
__add__ = add
__and__ = and_
__floordiv__ = floordiv
__index__ = index
__inv__ = inv
__invert__ = invert
__lshift__ = lshift
__mod__ = mod
__mul__ = mul
__matmul__ = matmul
__neg__ = neg
__or__ = or_
__pos__ = pos
__pow__ = pow
__rshift__ = rshift
__sub__ = sub
__truediv__ = truediv
__xor__ = xor
__concat__ = concat
__contains__ = contains
__delitem__ = delitem
__getitem__ = getitem
__setitem__ = setitem
__call__ = call
__iadd__ = iadd
__iand__ = iand
__iconcat__ = iconcat
__ifloordiv__ = ifloordiv
__ilshift__ = ilshift
__imod__ = imod
__imul__ = imul
__imatmul__ = imatmul
__ior__ = ior
__ipow__ = ipow
__irshift__ = irshift
__isub__ = isub
__itruediv__ = itruediv
__ixor__ = ixor

def _compare_digest(a, b):
    if type(a) is not type(b):
        if not (isinstance(a, (bytes, bytearray)) and isinstance(b, (bytes, bytearray))):
            raise TypeError('unsupported operand types(s) or combination of types')
    if len(a) != len(b):
        return False
    diff = 0
    for i in range(len(a)):
        x = a[i] if isinstance(a[i], int) else ord(a[i])
        y = b[i] if isinstance(b[i], int) else ord(b[i])
        diff |= (x ^ y)
    return diff == 0
)PYSRC";

constexpr const char* kNumbersSrc = R"PYSRC(
__all__ = ['Number', 'Complex', 'Real', 'Rational', 'Integral']

def _match_type(sub, allowed, registered):
    if sub in allowed:
        return True
    name = getattr(sub, '__name__', '')
    if name in allowed:
        return True
    for r in registered:
        if sub is r or name == getattr(r, '__name__', None):
            return True
    return False

class Number:
    _abc_registry = []
    @classmethod
    def register(cls, subclass):
        cls._abc_registry.append(subclass)
        return subclass
    def __subclasscheck__(cls, sub):
        return _match_type(sub, ('int', 'bool', 'float', 'complex'), cls._abc_registry) or (
            isinstance(sub, type) and issubclass(sub, cls) if False else False
        )
    def __instancecheck__(cls, obj):
        if isinstance(obj, (int, bool, float, complex)):
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        return False

class Complex(Number):
    _abc_registry = []
    def __subclasscheck__(cls, sub):
        return _match_type(sub, ('int', 'bool', 'float', 'complex'), cls._abc_registry)
    def __instancecheck__(cls, obj):
        if isinstance(obj, (int, bool, float, complex)):
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        return False

class Real(Complex):
    _abc_registry = []
    def __subclasscheck__(cls, sub):
        return _match_type(sub, ('int', 'bool', 'float'), cls._abc_registry)
    def __instancecheck__(cls, obj):
        if isinstance(obj, (int, bool, float)):
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        return False

class Rational(Real):
    _abc_registry = []
    def __subclasscheck__(cls, sub):
        return _match_type(sub, ('int', 'bool'), cls._abc_registry)
    def __instancecheck__(cls, obj):
        if isinstance(obj, (int, bool)):
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        return False

class Integral(Rational):
    _abc_registry = []
    def __subclasscheck__(cls, sub):
        return _match_type(sub, ('int', 'bool'), cls._abc_registry)
    def __instancecheck__(cls, obj):
        if isinstance(obj, (int, bool)):
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        return False
)PYSRC";

constexpr const char* kCollectionsAbcSrc = R"PYSRC(
__all__ = [
    'Awaitable', 'Coroutine', 'AsyncIterable', 'AsyncIterator', 'AsyncGenerator',
    'Hashable', 'Iterable', 'Iterator', 'Generator', 'Reversible', 'Sized',
    'Container', 'Callable', 'Collection', 'Set', 'MutableSet', 'Mapping',
    'MutableMapping', 'MappingView', 'KeysView', 'ItemsView', 'ValuesView',
    'Sequence', 'MutableSequence', 'ByteString', 'Buffer',
]

def _tname(x):
    if isinstance(x, str):
        return x
    return getattr(x, '__name__', type(x).__name__)

def _has_all(obj, attrs):
    for a in attrs:
        if not hasattr(obj, a):
            return False
    return True

class _ABCBase:
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ()
    @classmethod
    def register(cls, subclass):
        cls._abc_registry.append(subclass)
        return subclass
    def __subclasscheck__(cls, sub):
        tn = _tname(sub)
        if tn in cls._builtin_names:
            return True
        for r in cls._abc_registry:
            if sub is r or tn == _tname(r):
                return True
        if cls._required_attrs and _has_all(sub, cls._required_attrs):
            return True
        return False
    def __instancecheck__(cls, obj):
        tn = type(obj).__name__
        if tn in cls._builtin_names:
            return True
        for r in cls._abc_registry:
            if isinstance(obj, r):
                return True
        if cls._required_attrs and _has_all(obj, cls._required_attrs):
            return True
        return False

class Hashable(_ABCBase):
    _abc_registry = []
    _unhashable = ('list', 'dict', 'set', 'bytearray')
    def __subclasscheck__(cls, sub):
        tn = _tname(sub)
        if tn in cls._unhashable:
            return False
        if tn in ('int', 'float', 'bool', 'str', 'bytes', 'tuple', 'frozenset', 'NoneType', 'range', 'complex', 'type', 'function'):
            return True
        return getattr(sub, '__hash__', None) is not None
    def __instancecheck__(cls, obj):
        tn = type(obj).__name__
        if tn in cls._unhashable:
            return False
        if tn in ('int', 'float', 'bool', 'str', 'bytes', 'tuple', 'frozenset', 'NoneType', 'range', 'complex', 'type', 'function', 'builtin_function_or_method', 'method'):
            return True
        return getattr(obj, '__hash__', None) is not None

class Iterable(_ABCBase):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'dict', 'set', 'frozenset', 'range', 'generator')
    _required_attrs = ('__iter__',)

class Iterator(Iterable):
    _abc_registry = []
    _builtin_names = ('generator', 'iterator')
    _required_attrs = ('__iter__', '__next__')

class Reversible(Iterable):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'dict', 'range')
    _required_attrs = ('__reversed__',)

class Generator(Iterator):
    _abc_registry = []
    _builtin_names = ('generator',)
    _required_attrs = ('__iter__', '__next__', 'send', 'throw', 'close')

class Sized(_ABCBase):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'dict', 'set', 'frozenset', 'range')
    _required_attrs = ('__len__',)

class Container(_ABCBase):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'dict', 'set', 'frozenset', 'range')
    _required_attrs = ('__contains__',)

class Collection(Sized, Iterable, Container):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'dict', 'set', 'frozenset', 'range')
    _required_attrs = ('__len__', '__iter__', '__contains__')

class Callable(_ABCBase):
    _abc_registry = []
    _builtin_names = ('function', 'builtin_function_or_method', 'method', 'type')
    _required_attrs = ('__call__',)
    def __instancecheck__(cls, obj):
        return callable(obj)

class Sequence(Reversible, Collection):
    _abc_registry = []
    _builtin_names = ('list', 'tuple', 'str', 'bytes', 'bytearray', 'range')
    _required_attrs = ('__getitem__', '__len__')

class MutableSequence(Sequence):
    _abc_registry = []
    _builtin_names = ('list', 'bytearray')
    _required_attrs = ('__getitem__', '__setitem__', '__delitem__', '__len__', 'insert')

class ByteString(Sequence):
    _abc_registry = []
    _builtin_names = ('bytes', 'bytearray')
    _required_attrs = ()

class Set(Collection):
    _abc_registry = []
    _builtin_names = ('set', 'frozenset')
    _required_attrs = ('__contains__', '__iter__', '__len__', '__le__', '__lt__', '__eq__', '__ne__', '__gt__', '__ge__', '__and__', '__or__', '__sub__', '__xor__')

class MutableSet(Set):
    _abc_registry = []
    _builtin_names = ('set',)
    _required_attrs = ('__contains__', '__iter__', '__len__', 'add', 'discard')

class Mapping(Collection):
    _abc_registry = []
    _builtin_names = ('dict',)
    _required_attrs = ('__getitem__', '__iter__', '__len__', 'keys', 'items', 'values', 'get')

class MutableMapping(Mapping):
    _abc_registry = []
    _builtin_names = ('dict',)
    _required_attrs = ('__getitem__', '__setitem__', '__delitem__', '__iter__', '__len__')

class MappingView(Sized):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__len__',)

class KeysView(MappingView, Set):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__len__', '__iter__', '__contains__')

class ItemsView(MappingView, Set):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__len__', '__iter__', '__contains__')

class ValuesView(MappingView, Collection):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__len__', '__iter__', '__contains__')

class Awaitable(_ABCBase):
    _abc_registry = []
    _builtin_names = ('coroutine',)
    _required_attrs = ('__await__',)

class Coroutine(Awaitable):
    _abc_registry = []
    _builtin_names = ('coroutine',)
    _required_attrs = ('__await__', 'send', 'throw', 'close')

class AsyncIterable(_ABCBase):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__aiter__',)

class AsyncIterator(AsyncIterable):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__aiter__', '__anext__')

class AsyncGenerator(AsyncIterator):
    _abc_registry = []
    _builtin_names = ()
    _required_attrs = ('__aiter__', '__anext__', 'asend', 'athrow', 'aclose')

class Buffer(_ABCBase):
    _abc_registry = []
    _builtin_names = ('bytes', 'bytearray', 'memoryview')
    _required_attrs = ('__buffer__',)
)PYSRC";

constexpr const char* kPathlibSrc = R"PYSRC(
import os
import fnmatch

__all__ = ['PurePath', 'PurePosixPath', 'Path', 'PosixPath']

def _norm_path(p):
    if not p:
        return '.'
    is_abs = p.startswith('/')
    raw_parts = p.split('/')
    out = []
    for part in raw_parts:
        if not part or part == '.':
            continue
        out.append(part)
    if is_abs:
        return '/' + '/'.join(out)
    return '/'.join(out) if out else '.'

def _to_str(x):
    if isinstance(x, PurePath):
        return x._str
    if hasattr(x, '__fspath__'):
        return x.__fspath__()
    return str(x)

class PurePath:
    def __init__(self, *args):
        if not args:
            self._str = '.'
        else:
            acc = ''
            for a in args:
                s = _to_str(a)
                if not s:
                    continue
                if s.startswith('/'):
                    acc = s
                elif not acc or acc == '.':
                    acc = s
                elif acc.endswith('/'):
                    acc = acc + s
                else:
                    acc = acc + '/' + s
            self._str = _norm_path(acc)

    def __str__(self):
        return self._str

    def __fspath__(self):
        return self._str

    def __repr__(self):
        return type(self).__name__ + '(' + repr(self._str) + ')'

    def __eq__(self, other):
        if isinstance(other, PurePath):
            return self._str == other._str
        return False

    def __lt__(self, other):
        if isinstance(other, PurePath):
            return self._str < other._str
        raise TypeError("'<' not supported between instances")

    def __le__(self, other):
        return self == other or self < other

    def __gt__(self, other):
        return not (self <= other)

    def __ge__(self, other):
        return not (self < other)

    def __hash__(self):
        return hash(self._str)

    def __truediv__(self, other):
        return type(self)(self._str, _to_str(other))

    def __rtruediv__(self, other):
        return type(self)(_to_str(other), self._str)

    @property
    def parts(self):
        if self._str == '.':
            return ()
        if self._str == '/':
            return ('/',)
        if self._str.startswith('/'):
            return tuple(['/'] + [p for p in self._str[1:].split('/') if p])
        return tuple([p for p in self._str.split('/') if p])

    @property
    def drive(self):
        return ''

    @property
    def root(self):
        return '/' if self._str.startswith('/') else ''

    @property
    def anchor(self):
        return self.root

    @property
    def name(self):
        ps = self.parts
        if not ps or (len(ps) == 1 and ps[0] == '/'):
            return ''
        return ps[-1]

    @property
    def suffixes(self):
        n = self.name
        if not n or n.endswith('.'):
            return []
        stripped = n.lstrip('.')
        if '.' not in stripped:
            return []
        return ['.' + s for s in stripped.split('.')[1:]]

    @property
    def suffix(self):
        s = self.suffixes
        return s[-1] if s else ''

    @property
    def stem(self):
        n = self.name
        suf = self.suffix
        if suf:
            return n[:-len(suf)]
        return n

    @property
    def parent(self):
        ps = self.parts
        if len(ps) <= 1:
            if ps and ps[0] == '/':
                return type(self)('/')
            return type(self)('.')
        if ps[0] == '/':
            if len(ps) == 2:
                return type(self)('/')
            return type(self)('/' + '/'.join(ps[1:-1]))
        return type(self)('/'.join(ps[:-1]))

    @property
    def parents(self):
        res = []
        cur = self
        while True:
            p = cur.parent
            if p == cur:
                break
            res.append(p)
            cur = p
        return tuple(res)

    def is_absolute(self):
        return self._str.startswith('/')

    def as_posix(self):
        return self._str

    def joinpath(self, *other):
        return type(self)(self._str, *other)

    def with_name(self, name):
        if not self.name:
            raise ValueError(repr(self) + ' has an empty name')
        if '/' in name or not name or name in ('.', '..'):
            raise ValueError('Invalid name ' + repr(name))
        return self.parent / name

    def with_stem(self, stem):
        return self.with_name(stem + self.suffix)

    def with_suffix(self, suffix):
        if suffix and (not suffix.startswith('.') or suffix == '.' or '/' in suffix):
            raise ValueError('Invalid suffix ' + repr(suffix))
        return self.with_name(self.stem + suffix)

    def relative_to(self, other):
        o = _to_str(other)
        o_norm = _norm_path(o)
        if self._str == o_norm:
            return type(self)('.')
        prefix = o_norm if o_norm.endswith('/') else o_norm + '/'
        if self._str.startswith(prefix):
            return type(self)(self._str[len(prefix):])
        raise ValueError(repr(self._str) + ' is not in the subpath of ' + repr(o_norm))

    def match(self, pattern):
        pat_parts = [p for p in pattern.split('/') if p]
        my_parts = [p for p in self.parts if p != '/']
        if not pat_parts:
            raise ValueError('empty pattern')
        if len(pat_parts) > len(my_parts):
            return False
        tail = my_parts[len(my_parts) - len(pat_parts):]
        for mp, pp in zip(tail, pat_parts):
            if not fnmatch.fnmatch(mp, pp):
                return False
        return True

class PurePosixPath(PurePath):
    pass

class Path(PurePath):
    @classmethod
    def cwd(cls):
        return cls(os.getcwd())

    @classmethod
    def home(cls):
        return cls(os.environ.get('HOME', '/'))

    def exists(self):
        return os.path.exists(self._str)

    def is_file(self):
        return os.path.isfile(self._str)

    def is_dir(self):
        return os.path.isdir(self._str)

    def resolve(self):
        if self.is_absolute():
            p = self._str
        else:
            p = os.path.join(os.getcwd(), self._str)
        parts = []
        for seg in p.split('/'):
            if not seg or seg == '.':
                continue
            if seg == '..':
                if parts:
                    parts.pop()
            else:
                parts.append(seg)
        return type(self)('/' + '/'.join(parts))

    def mkdir(self, mode=0o777, parents=False, exist_ok=False):
        if exist_ok and os.path.isdir(self._str):
            return
        if parents:
            os.makedirs(self._str, exist_ok=exist_ok)
        else:
            os.mkdir(self._str)

    def rmdir(self):
        os.rmdir(self._str)

    def unlink(self, missing_ok=False):
        if missing_ok and not self.exists():
            return
        os.remove(self._str)

    def rename(self, target):
        t = _to_str(target)
        os.rename(self._str, t)
        return type(self)(t)

    def touch(self, exist_ok=True):
        if not exist_ok and self.exists():
            raise FileExistsError('File exists: ' + self._str)
        with open(self._str, 'a') as f:
            pass

    def open(self, mode='r', encoding=None):
        return open(self._str, mode)

    def read_text(self, encoding='utf-8'):
        with open(self._str, 'r') as f:
            return f.read()

    def write_text(self, data, encoding='utf-8'):
        with open(self._str, 'w') as f:
            f.write(data)
        return len(data)

    def read_bytes(self):
        with open(self._str, 'rb') as f:
            return f.read()

    def write_bytes(self, data):
        with open(self._str, 'wb') as f:
            f.write(data)
        return len(data)

    def iterdir(self):
        res = []
        for name in os.listdir(self._str):
            res.append(self / name)
        return iter(res)

    def glob(self, pattern):
        res = []
        for name in os.listdir(self._str):
            if fnmatch.fnmatch(name, pattern):
                res.append(self / name)
        return iter(res)

    def rglob(self, pattern):
        res = []
        def _walk(d):
            for name in os.listdir(d._str):
                child = d / name
                if fnmatch.fnmatch(name, pattern):
                    res.append(child)
                if child.is_dir():
                    _walk(child)
        _walk(self)
        return iter(res)

class PosixPath(Path):
    pass
)PYSRC";

constexpr const char* kDataclassesSrc = R"PYSRC(
__all__ = [
    'dataclass', 'field', 'Field', 'FrozenInstanceError',
    'fields', 'asdict', 'astuple', 'is_dataclass', 'replace', 'MISSING',
]

class _MISSING_TYPE:
    def __repr__(self):
        return '<dataclasses._MISSING_TYPE>'

MISSING = _MISSING_TYPE()

class FrozenInstanceError(AttributeError):
    pass

class Field:
    def __init__(self, default, default_factory, init, repr_, hash_, compare, metadata, kw_only=False):
        self.name = None
        self.type = None
        self.default = default
        self.default_factory = default_factory
        self.init = init
        self.repr = repr_
        self.hash = hash_
        self.compare = compare
        self.metadata = metadata if metadata is not None else {}
        self.kw_only = kw_only

    def __repr__(self):
        return ('Field(name=' + repr(self.name) + ',type=' + repr(self.type) +
                ',default=' + repr(self.default) + ',default_factory=' + repr(self.default_factory) +
                ',init=' + repr(self.init) + ',repr=' + repr(self.repr) +
                ',compare=' + repr(self.compare) + ')')

def field(*, default=MISSING, default_factory=MISSING, init=True, repr=True,
          hash=None, compare=True, metadata=None, kw_only=False):
    if default is not MISSING and default_factory is not MISSING:
        raise ValueError('cannot specify both default and default_factory')
    return Field(default, default_factory, init, repr, hash, compare, metadata, kw_only)

def _collect_fields(cls):
    collected = {}
    bases = getattr(cls, '__bases__', ())
    for b in bases:
        bf = getattr(b, '__dataclass_fields__', None)
        if bf:
            for k, v in bf.items():
                collected[k] = v
    anns = getattr(cls, '__annotations__', {})
    for name, typ in anns.items():
        if hasattr(cls, name):
            val = getattr(cls, name)
            if isinstance(val, Field):
                f = val
            else:
                f = Field(val, MISSING, True, True, None, True, {}, False)
        else:
            f = Field(MISSING, MISSING, True, True, None, True, {}, False)
        f.name = name
        f.type = typ
        collected[name] = f
    return collected

def _process_class(cls, init, repr_, eq, order, frozen, kw_only):
    dc_fields = _collect_fields(cls)
    field_list = list(dc_fields.values())
    cls.__dataclass_fields__ = dc_fields
    cls.__dataclass_params__ = {'init': init, 'repr': repr_, 'eq': eq, 'order': order, 'frozen': frozen}

    if init:
        init_fields = [f for f in field_list if f.init]
        def __init__(self, *args, **kwargs):
            n_args = len(args)
            if n_args > len(init_fields):
                raise TypeError(cls.__name__ + '.__init__() takes at most ' + str(len(init_fields)) + ' positional arguments')
            bound = {}
            for i in range(n_args):
                f = init_fields[i]
                bound[f.name] = args[i]
            for k, v in kwargs.items():
                if k in bound:
                    raise TypeError(cls.__name__ + '.__init__() got multiple values for argument ' + repr(k))
                bound[k] = v
            for f in init_fields:
                if f.name in bound:
                    val = bound[f.name]
                elif f.default is not MISSING:
                    val = f.default
                elif f.default_factory is not MISSING:
                    val = f.default_factory()
                else:
                    raise TypeError(cls.__name__ + '.__init__() missing required argument: ' + repr(f.name))
                setattr(self, f.name, val)
            for f in field_list:
                if not f.init:
                    if f.default is not MISSING:
                        setattr(self, f.name, f.default)
                    elif f.default_factory is not MISSING:
                        setattr(self, f.name, f.default_factory())
            if hasattr(self, '__post_init__'):
                self.__post_init__()
        cls.__init__ = __init__

    if repr_:
        repr_fields = [f for f in field_list if f.repr]
        def __repr__(self):
            parts = [f.name + '=' + repr(getattr(self, f.name)) for f in repr_fields]
            return type(self).__name__ + '(' + ', '.join(parts) + ')'
        cls.__repr__ = __repr__

    cmp_fields = [f for f in field_list if f.compare]
    if eq:
        def __eq__(self, other):
            if type(other) is not type(self):
                return False
            for f in cmp_fields:
                if getattr(self, f.name) != getattr(other, f.name):
                    return False
            return True
        cls.__eq__ = __eq__

    if order:
        def _cmp_tuple(obj):
            return tuple([getattr(obj, f.name) for f in cmp_fields])
        def __lt__(self, other):
            if type(other) is not type(self):
                raise TypeError("'<' not supported between instances")
            return _cmp_tuple(self) < _cmp_tuple(other)
        def __le__(self, other):
            if type(other) is not type(self):
                raise TypeError("'<=' not supported between instances")
            return _cmp_tuple(self) <= _cmp_tuple(other)
        def __gt__(self, other):
            if type(other) is not type(self):
                raise TypeError("'>' not supported between instances")
            return _cmp_tuple(self) > _cmp_tuple(other)
        def __ge__(self, other):
            if type(other) is not type(self):
                raise TypeError("'>=' not supported between instances")
            return _cmp_tuple(self) >= _cmp_tuple(other)
        cls.__lt__ = __lt__
        cls.__le__ = __le__
        cls.__gt__ = __gt__
        cls.__ge__ = __ge__

    if frozen:
        def __hash__(self):
            return hash(tuple([getattr(self, f.name) for f in cmp_fields]))
        cls.__hash__ = __hash__

    return cls

def dataclass(cls=None, *, init=True, repr=True, eq=True, order=False,
              unsafe_hash=False, frozen=False, kw_only=False):
    def wrap(c):
        return _process_class(c, init, repr, eq, order, frozen, kw_only)
    if cls is None:
        return wrap
    return wrap(cls)

def is_dataclass(obj):
    return hasattr(obj, '__dataclass_fields__')

def fields(class_or_instance):
    fs = getattr(class_or_instance, '__dataclass_fields__', None)
    if fs is None:
        raise TypeError('must be called with a dataclass type or instance')
    return tuple(fs.values())

def _asdict_inner(obj):
    if is_dataclass(obj) and not isinstance(obj, type):
        res = {}
        for f in fields(obj):
            res[f.name] = _asdict_inner(getattr(obj, f.name))
        return res
    if isinstance(obj, list):
        return [_asdict_inner(v) for v in obj]
    if isinstance(obj, tuple):
        return tuple([_asdict_inner(v) for v in obj])
    if isinstance(obj, dict):
        res = {}
        for k, v in obj.items():
            res[_asdict_inner(k)] = _asdict_inner(v)
        return res
    return obj

def asdict(obj):
    if not (is_dataclass(obj) and not isinstance(obj, type)):
        raise TypeError('asdict() should be called on dataclass instances')
    return _asdict_inner(obj)

def _astuple_inner(obj):
    if is_dataclass(obj) and not isinstance(obj, type):
        return tuple([_astuple_inner(getattr(obj, f.name)) for f in fields(obj)])
    if isinstance(obj, list):
        return [_astuple_inner(v) for v in obj]
    if isinstance(obj, tuple):
        return tuple([_astuple_inner(v) for v in obj])
    if isinstance(obj, dict):
        res = {}
        for k, v in obj.items():
            res[_astuple_inner(k)] = _astuple_inner(v)
        return res
    return obj

def astuple(obj):
    if not (is_dataclass(obj) and not isinstance(obj, type)):
        raise TypeError('astuple() should be called on dataclass instances')
    return _astuple_inner(obj)

def replace(obj, **changes):
    if not (is_dataclass(obj) and not isinstance(obj, type)):
        raise TypeError('replace() should be called on dataclass instances')
    kw = {}
    for f in fields(obj):
        if not f.init:
            continue
        if f.name in changes:
            kw[f.name] = changes[f.name]
        else:
            kw[f.name] = getattr(obj, f.name)
    return type(obj)(**kw)
)PYSRC";

constexpr const char* kUrllibSrc = R"PYSRC(
from urllib import parse
)PYSRC";

constexpr const char* kUrllibParseSrc = R"PYSRC(
__all__ = [
    'quote', 'quote_plus', 'unquote', 'unquote_plus',
    'urlencode', 'urlparse', 'urlunparse', 'urlsplit', 'urlunsplit',
    'urljoin', 'parse_qs', 'parse_qsl', 'ParseResult', 'SplitResult',
]

_ALWAYS_SAFE = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-~'
_HEX = '0123456789ABCDEF'

def quote(string, safe='/', encoding='utf-8'):
    if isinstance(string, bytes):
        data = string
    else:
        data = str(string).encode(encoding)
    safe_set = set(_ALWAYS_SAFE + (safe if isinstance(safe, str) else ''))
    out = []
    for b in data:
        ch = chr(b)
        if b < 128 and ch in safe_set:
            out.append(ch)
        else:
            out.append('%' + _HEX[(b >> 4) & 0xF] + _HEX[b & 0xF])
    return ''.join(out)

def quote_plus(string, safe='', encoding='utf-8'):
    if ' ' not in str(string):
        return quote(string, safe, encoding)
    return quote(string, safe + ' ', encoding).replace(' ', '+')

def _hex_val(ch):
    o = ord(ch)
    if 48 <= o <= 57:
        return o - 48
    if 65 <= o <= 70:
        return o - 55
    if 97 <= o <= 102:
        return o - 87
    return -1

def unquote(string, encoding='utf-8'):
    s = str(string)
    if '%' not in s:
        return s
    raw = []
    i = 0
    n = len(s)
    while i < n:
        if s[i] == '%' and i + 2 < n:
            hi = _hex_val(s[i + 1])
            lo = _hex_val(s[i + 2])
            if hi >= 0 and lo >= 0:
                raw.append((hi << 4) | lo)
                i += 3
                continue
        for b in s[i].encode(encoding):
            raw.append(b)
        i += 1
    return bytes(raw).decode(encoding)

def unquote_plus(string, encoding='utf-8'):
    return unquote(str(string).replace('+', ' '), encoding)

def urlencode(query, doseq=False, safe='', encoding='utf-8'):
    if isinstance(query, dict):
        items = list(query.items())
    else:
        items = list(query)
    parts = []
    for k, v in items:
        ek = quote_plus(str(k), safe, encoding)
        if doseq and isinstance(v, (list, tuple)):
            for elem in v:
                parts.append(ek + '=' + quote_plus(str(elem), safe, encoding))
        else:
            parts.append(ek + '=' + quote_plus(str(v), safe, encoding))
    return '&'.join(parts)

def parse_qsl(qs, keep_blank_values=False):
    if not qs:
        return []
    out = []
    for pair in qs.split('&'):
        if not pair:
            continue
        if '=' in pair:
            idx = pair.find('=')
            k = unquote_plus(pair[:idx])
            v = unquote_plus(pair[idx + 1:])
            if v or keep_blank_values:
                out.append((k, v))
        elif keep_blank_values:
            out.append((unquote_plus(pair), ''))
    return out

def parse_qs(qs, keep_blank_values=False):
    out = {}
    for k, v in parse_qsl(qs, keep_blank_values):
        if k in out:
            out[k].append(v)
        else:
            out[k] = [v]
    return out

class ParseResult:
    def __init__(self, scheme, netloc, path, params, query, fragment):
        self.scheme = scheme
        self.netloc = netloc
        self.path = path
        self.params = params
        self.query = query
        self.fragment = fragment
        self._tuple = (scheme, netloc, path, params, query, fragment)

    @property
    def hostname(self):
        nl = self.netloc
        if '@' in nl:
            nl = nl.split('@', 1)[1]
        if ':' in nl:
            nl = nl.split(':', 1)[0]
        return nl.lower() if nl else None

    @property
    def port(self):
        nl = self.netloc
        if '@' in nl:
            nl = nl.split('@', 1)[1]
        if ':' in nl:
            p = nl.split(':', 1)[1]
            if p:
                return int(p)
        return None

    def geturl(self):
        return urlunparse(self._tuple)

    def __getitem__(self, idx):
        return self._tuple[idx]

    def __len__(self):
        return 6

    def __iter__(self):
        return iter(self._tuple)

    def __eq__(self, other):
        if isinstance(other, ParseResult):
            return self._tuple == other._tuple
        if isinstance(other, tuple):
            return self._tuple == other
        return False

    def __repr__(self):
        return ('ParseResult(scheme=' + repr(self.scheme) + ', netloc=' + repr(self.netloc) +
                ', path=' + repr(self.path) + ', params=' + repr(self.params) +
                ', query=' + repr(self.query) + ', fragment=' + repr(self.fragment) + ')')

class SplitResult:
    def __init__(self, scheme, netloc, path, query, fragment):
        self.scheme = scheme
        self.netloc = netloc
        self.path = path
        self.query = query
        self.fragment = fragment
        self._tuple = (scheme, netloc, path, query, fragment)

    def geturl(self):
        return urlunsplit(self._tuple)

    def __getitem__(self, idx):
        return self._tuple[idx]

    def __len__(self):
        return 5

    def __iter__(self):
        return iter(self._tuple)

    def __eq__(self, other):
        if isinstance(other, SplitResult):
            return self._tuple == other._tuple
        if isinstance(other, tuple):
            return self._tuple == other
        return False

    def __repr__(self):
        return ('SplitResult(scheme=' + repr(self.scheme) + ', netloc=' + repr(self.netloc) +
                ', path=' + repr(self.path) + ', query=' + repr(self.query) +
                ', fragment=' + repr(self.fragment) + ')')

def urlsplit(url, scheme='', allow_fragments=True):
    url = str(url)
    netloc = ''
    query = ''
    fragment = ''
    i = url.find(':')
    if i > 0:
        cand = url[:i]
        ok = True
        for ch in cand:
            if not (ch.isalnum() or ch in '+-.') :
                ok = False
                break
        if ok and cand[0].isalpha():
            scheme = cand.lower()
            url = url[i + 1:]
    if url.startswith('//'):
        rest = url[2:]
        delim = len(rest)
        for ch in ('/', '?', '#'):
            pos = rest.find(ch)
            if pos >= 0 and pos < delim:
                delim = pos
        netloc = rest[:delim]
        url = rest[delim:]
    if allow_fragments and '#' in url:
        idx = url.find('#')
        fragment = url[idx + 1:]
        url = url[:idx]
    if '?' in url:
        idx = url.find('?')
        query = url[idx + 1:]
        url = url[:idx]
    return SplitResult(scheme, netloc, url, query, fragment)

def urlparse(url, scheme='', allow_fragments=True):
    sp = urlsplit(url, scheme, allow_fragments)
    path = sp.path
    params = ''
    if ';' in path:
        idx = path.find(';')
        params = path[idx + 1:]
        path = path[:idx]
    return ParseResult(sp.scheme, sp.netloc, path, params, sp.query, sp.fragment)

def urlunsplit(components):
    scheme, netloc, path, query, fragment = components
    res = ''
    if scheme:
        res += scheme + ':'
    if netloc or (scheme in ('http', 'https', 'ftp', 'file') and path.startswith('/')):
        res += '//' + netloc
    res += path
    if query:
        res += '?' + query
    if fragment:
        res += '#' + fragment
    return res

def urlunparse(components):
    scheme, netloc, path, params, query, fragment = components
    if params:
        path = path + ';' + params
    return urlunsplit((scheme, netloc, path, query, fragment))

def _remove_dot_segments(path):
    segs = path.split('/')
    out = []
    trailing_slash = path.endswith('/') or path.endswith('/.') or path.endswith('/..')
    for s in segs:
        if s == '' or s == '.':
            continue
        if s == '..':
            if out:
                out.pop()
        else:
            out.append(s)
    res = '/' + '/'.join(out)
    if trailing_slash and not res.endswith('/'):
        res += '/'
    return res

def urljoin(base, url, allow_fragments=True):
    if not base:
        return url
    if not url:
        return base
    b = urlparse(base, '', allow_fragments)
    u = urlparse(url, '', allow_fragments)
    if u.scheme and u.scheme != b.scheme:
        return url
    scheme = u.scheme or b.scheme
    if u.netloc:
        return urlunparse((scheme, u.netloc, _remove_dot_segments(u.path) if u.path else '', u.params, u.query, u.fragment))
    if not u.path and not u.params:
        if not u.query:
            return urlunparse((scheme, b.netloc, b.path, b.params, b.query, u.fragment or b.fragment))
        return urlunparse((scheme, b.netloc, b.path, b.params, u.query, u.fragment))
    if u.path.startswith('/'):
        path = _remove_dot_segments(u.path)
    else:
        bpath = b.path
        if '/' in bpath:
            bdir = bpath[:bpath.rfind('/') + 1]
        else:
            bdir = '/'
        path = _remove_dot_segments(bdir + u.path)
    return urlunparse((scheme, b.netloc, path, u.params, u.query, u.fragment))
)PYSRC";

constexpr const char* kContextlibSrc = R"PYSRC(
__all__ = [
    'AbstractContextManager', 'contextmanager', 'suppress',
    'nullcontext', 'ExitStack', 'closing', 'redirect_stdout',
]

class AbstractContextManager:
    def __enter__(self):
        return self
    def __exit__(self, exc_type, exc_val, exc_tb):
        return None

class _GeneratorContextManager(AbstractContextManager):
    def __init__(self, func, args, kwargs):
        self.gen = func(*args, **kwargs)
    def __enter__(self):
        try:
            return next(self.gen)
        except StopIteration:
            raise RuntimeError("generator didn't yield")
    def __exit__(self, exc_type, exc_val, exc_tb):
        if exc_type is None:
            try:
                next(self.gen)
            except StopIteration:
                return False
            raise RuntimeError("generator didn't stop")
        else:
            try:
                next(self.gen)
            except StopIteration:
                return False
            return False

def contextmanager(func):
    def helper(*args, **kwargs):
        return _GeneratorContextManager(func, args, kwargs)
    return helper

class suppress(AbstractContextManager):
    def __init__(self, *exceptions):
        self._exceptions = exceptions
    def __enter__(self):
        return None
    def __exit__(self, exc_type, exc_val, exc_tb):
        if exc_type is None:
            return False
        for ex in self._exceptions:
            if exc_type is ex:
                return True
            ex_name = getattr(ex, '__name__', str(ex))
            et_name = exc_type if isinstance(exc_type, str) else getattr(exc_type, '__name__', str(exc_type))
            if et_name == ex_name or ex_name == 'Exception' or ex_name == 'BaseException':
                return True
            try:
                if issubclass(exc_type, ex):
                    return True
            except TypeError:
                pass
        return False

class nullcontext(AbstractContextManager):
    def __init__(self, enter_result=None):
        self.enter_result = enter_result
    def __enter__(self):
        return self.enter_result
    def __exit__(self, *excinfo):
        return False

class closing(AbstractContextManager):
    def __init__(self, thing):
        self.thing = thing
    def __enter__(self):
        return self.thing
    def __exit__(self, *exc_info):
        self.thing.close()
        return False

class ExitStack(AbstractContextManager):
    def __init__(self):
        self._exit_callbacks = []

    def enter_context(self, cm):
        res = cm.__enter__()
        self._exit_callbacks.append(cm.__exit__)
        return res

    def push(self, exit_obj):
        if hasattr(exit_obj, '__exit__'):
            self._exit_callbacks.append(exit_obj.__exit__)
        else:
            self._exit_callbacks.append(exit_obj)
        return exit_obj

    def callback(self, fn, *args, **kwargs):
        def _exit_cb(exc_type, exc_val, exc_tb):
            fn(*args, **kwargs)
            return False
        self._exit_callbacks.append(_exit_cb)
        return fn

    def pop_all(self):
        new_stack = type(self)()
        new_stack._exit_callbacks = self._exit_callbacks
        self._exit_callbacks = []
        return new_stack

    def close(self):
        self.__exit__(None, None, None)

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        suppressed = False
        while self._exit_callbacks:
            cb = self._exit_callbacks.pop()
            if cb(exc_type, exc_val, exc_tb):
                suppressed = True
                exc_type = None
                exc_val = None
                exc_tb = None
        return suppressed

class redirect_stdout(AbstractContextManager):
    def __init__(self, new_target):
        self._new_target = new_target
    def __enter__(self):
        return self._new_target
    def __exit__(self, exc_type, exc_val, exc_tb):
        return False
)PYSRC";

constexpr const char* kCollectionsSrc = R"PYSRC(
from collections import abc

__all__ = ['Counter', 'OrderedDict', 'defaultdict', 'deque', 'namedtuple', 'ChainMap', 'abc']

OrderedDict = dict

def Counter(iterable=None, **kwargs):
    d = {}
    if iterable is not None:
        if isinstance(iterable, dict):
            for k, v in iterable.items():
                d[k] = v
        else:
            for item in iterable:
                d[item] = d.get(item, 0) + 1
    for k, v in kwargs.items():
        d[k] = d.get(k, 0) + v
    return d

class defaultdict(dict):
    def __init__(self, default_factory=None, *args, **kwargs):
        self.default_factory = default_factory
        self._data = {}
        if args:
            a0 = args[0]
            if isinstance(a0, dict):
                for k, v in a0.items():
                    self._data[k] = v
            else:
                for k, v in a0:
                    self._data[k] = v
        for k, v in kwargs.items():
            self._data[k] = v
    def __getitem__(self, key):
        if key in self._data:
            return self._data[key]
        if self.default_factory is None:
            raise KeyError(key)
        val = self.default_factory()
        self._data[key] = val
        return val
    def __setitem__(self, key, val):
        self._data[key] = val
    def __delitem__(self, key):
        del self._data[key]
    def __contains__(self, key):
        return key in self._data
    def __len__(self):
        return len(self._data)
    def __iter__(self):
        return iter(self._data)
    def keys(self): return self._data.keys()
    def values(self): return self._data.values()
    def items(self): return self._data.items()
    def get(self, k, d=None): return self._data.get(k, d)
    def __repr__(self): return 'defaultdict(' + repr(self.default_factory) + ', ' + repr(self._data) + ')'

class deque:
    def __init__(self, iterable=(), maxlen=None):
        self._maxlen = maxlen
        self._items = list(iterable)
        if maxlen is not None and len(self._items) > maxlen:
            self._items = self._items[-maxlen:] if maxlen > 0 else []
    @property
    def maxlen(self): return self._maxlen
    def append(self, x):
        self._items.append(x)
        if self._maxlen is not None and len(self._items) > self._maxlen:
            self._items.pop(0)
    def appendleft(self, x):
        self._items.insert(0, x)
        if self._maxlen is not None and len(self._items) > self._maxlen:
            self._items.pop()
    def pop(self):
        if not self._items:
            raise IndexError('pop from an empty deque')
        return self._items.pop()
    def popleft(self):
        if not self._items:
            raise IndexError('pop from an empty deque')
        return self._items.pop(0)
    def extend(self, it):
        for x in it:
            self.append(x)
    def extendleft(self, it):
        for x in it:
            self.appendleft(x)
    def clear(self): self._items.clear()
    def copy(self): return deque(self._items, self._maxlen)
    def rotate(self, n=1):
        if not self._items:
            return
        k = n % len(self._items)
        if k:
            self._items = self._items[-k:] + self._items[:-k]
    def __len__(self): return len(self._items)
    def __bool__(self): return len(self._items) > 0
    def __iter__(self): return iter(self._items)
    def __getitem__(self, idx): return self._items[idx]
    def __setitem__(self, idx, val): self._items[idx] = val
    def __contains__(self, x): return x in self._items
    def __eq__(self, other):
        if isinstance(other, deque):
            return self._items == other._items
        return False
    def __repr__(self): return 'deque(' + repr(self._items) + ')'

class ChainMap:
    def __init__(self, *maps):
        self.maps = list(maps) if maps else [{}]
    def __getitem__(self, key):
        for m in self.maps:
            if key in m:
                return m[key]
        raise KeyError(key)
    def __setitem__(self, key, val):
        self.maps[0][key] = val
    def __delitem__(self, key):
        del self.maps[0][key]
    def __contains__(self, key):
        for m in self.maps:
            if key in m:
                return True
        return False
    def get(self, key, default=None):
        for m in self.maps:
            if key in m:
                return m[key]
        return default
    def keys(self):
        seen = {}
        for m in reversed(self.maps):
            for k in m:
                seen[k] = None
        return list(seen.keys())
    def __len__(self): return len(self.keys())
    def __iter__(self): return iter(self.keys())
    def new_child(self, m=None):
        return ChainMap({} if m is None else m, *self.maps)
    @property
    def parents(self):
        return ChainMap(*self.maps[1:])
    def __repr__(self):
        return 'ChainMap(' + ', '.join([repr(m) for m in self.maps]) + ')'

def namedtuple(typename, field_names, *, rename=False, defaults=None, module=None):
    if isinstance(field_names, str):
        fnames = [f for f in field_names.replace(',', ' ').split() if f]
    else:
        fnames = list(field_names)
    fnames = tuple(fnames)
    defs = tuple(defaults) if defaults is not None else ()
    class _NT:
        _fields = fnames
        def __init__(self, *args, **kwargs):
            vals = list(args)
            n_req = len(fnames) - len(defs)
            for i in range(len(vals), len(fnames)):
                fn = fnames[i]
                if fn in kwargs:
                    vals.append(kwargs[fn])
                elif i >= n_req:
                    vals.append(defs[i - n_req])
                else:
                    raise TypeError(typename + '() missing required argument: ' + repr(fn))
            self._tuple = tuple(vals)
            for i in range(len(fnames)):
                setattr(self, fnames[i], vals[i])
        def _asdict(self):
            d = {}
            for i in range(len(fnames)):
                d[fnames[i]] = self._tuple[i]
            return d
        def _replace(self, **kw):
            d = self._asdict()
            for k, v in kw.items():
                d[k] = v
            return _NT(**d)
        def __getitem__(self, idx): return self._tuple[idx]
        def __len__(self): return len(self._tuple)
        def __iter__(self): return iter(self._tuple)
        def __eq__(self, other):
            if isinstance(other, _NT):
                return self._tuple == other._tuple
            if isinstance(other, tuple):
                return self._tuple == other
            return False
        def __hash__(self): return hash(self._tuple)
        def __repr__(self):
            parts = [fnames[i] + '=' + repr(self._tuple[i]) for i in range(len(fnames))]
            return typename + '(' + ', '.join(parts) + ')'
    _NT.__name__ = typename
    return _NT
)PYSRC";

const std::array<EmbeddedModule, 11> kModules = {{
    {"operator", kOperatorSrc, false},
    {"_operator", kOperatorSrc, false},
    {"numbers", kNumbersSrc, false},
    {"collections", kCollectionsSrc, true},
    {"_collections", kCollectionsSrc, true},
    {"collections.abc", kCollectionsAbcSrc, false},
    {"pathlib", kPathlibSrc, false},
    {"dataclasses", kDataclassesSrc, false},
    {"urllib", kUrllibSrc, true},
    {"urllib.parse", kUrllibParseSrc, false},
    {"contextlib", kContextlibSrc, false},
}};

} // namespace

const EmbeddedModule* find_embedded_module(const std::string& name) {
    for (const auto& m : kModules) {
        if (name == m.name) return &m;
    }
    return nullptr;
}

} // namespace pysafe
