# PySafeVM — C++23 Bellek Açısından Güvenli ve Hızlı Python Derleyici + Yorumlayıcı

**PySafeVM**, Python 3 sözdizimini değiştirmeden çalıştıran, **`libpython` köprüsü olmadan** saf C++23 ile yazılmış, bellek açısından güvenli (memory-safe) bir **derleyici + yorumlayıcı + yerel Linux ELF üretici** sistemidir.

## Çalışma Modları

1. **Yorumlayıcı / Sanal Makine (VM) Modu**:
   - `./build-release/pysafe script.py`
   - `./build-release/pysafe -c "print([x*x for x in range(8)])"`
   - `./build-release/pysafe` (etkileşimli çok satırlı REPL)
2. **Bytecode Derleyici Modu (`.psbc`)**:
   - `./build-release/pysafe --compile script.py -o script.psbc`
   - `./build-release/pysafe script.psbc`
   - `./build-release/pysafe --dis script.py` (bytecode disassembler)
3. **Yerel Linux ELF Üretimi Modu (`--emit-elf`)**:
   - `./build-release/pysafe --emit-elf script.py -o app.elf`
   - Saf sayısal fonksiyonları otomatik olarak yerel x86-64 C++23 makine koduna AOT derler, dinamik Python ve modül sistemini `libpysafe_core.a` ile gömer ve **`libpython` bağımlılığı olmayan** bağımsız bir `ELF 64-bit LSB executable` üretir.
4. **Yerel `venv` ve `pip` İstemcisi (Saf C++23, `libpython` Yok)**:
   - Sanal ortam oluşturma: `./build-release/pysafe -m venv myenv` (veya Python içinden `import venv; venv.create("myenv")`)
   - Aktivasyon: `source myenv/bin/activate` (`bin/pysafe`, `bin/python`, `bin/pip`, `pyvenv.cfg`, izole `site-packages`)
   - Paket yönetimi (`libcurl` + PyPI JSON API + SHA-256 doğrulama + `zlib` Zip-Slip korumalı `.whl` çıkarıcı):
     - `myenv/bin/pip install <paket> [paket==sürüm] [yerel.whl] [-e .] [git+https://...@tag#subdirectory=...] [-r requirements.txt]`
     - `myenv/bin/pip list` / `freeze` / `show <paket>` / `info <paket>` / `uninstall -y <paket>`
5. **Yerel `.so` / FFI Mekanizması (`libffi` + `dlopen`/`dlsym` + `ctypes`)**:
   - Standart Python `ctypes` arayüzü: `ctypes.CDLL("./libcalc.so")`, `argtypes`, `restype`, `byref`, `create_string_buffer`, `sizeof`, tüm `c_int*`/`c_uint*`/`c_float`/`c_double`/`c_bool`/`c_char_p`/`c_void_p` türleri.
   - Doğrudan `.so` import: `import fastmath` (`fastmath.so`, `libfastmath.so`, `fastmath.cpython-*.so` otomatik bulunur ve `libffi` ile çağrılır).
   - Bellek güvenliği: `std::shared_ptr<void>` RAII `dlclose` yönetimi, `std::shared_ptr<CStorage>` ile sallanan işaretçi (dangling pointer) korumalı `byref` ve sınır kontrollü tamponlar.

## `libpython` Olmadan Modül ve `pip` Paketi Yükleme

- **Doğrudan `.py` / Paket Yükleyici ([module_loader.cpp](src/module_loader.cpp))**: `CWD`, `$PYTHONPATH`, `$VIRTUAL_ENV/lib/python*/site-packages`, `~/.local/lib/python*/site-packages`, `/usr/lib*/python*/site-packages` ve sistem Python stdlib `.py` dizinlerinden `.py` ve `__init__.py` dosyalarını doğrudan okuyup PySafe lexer/parser/compiler/VM ile çalıştırır.
- **Saf C++23 Gömülü Stdlib ([stdlib_modules.cpp](src/stdlib_modules.cpp))**: `sys`, `math`, `time`, `os`, `os.path`, `json`, `re`, `random`, `hashlib`, `base64`, `zlib`, `itertools`, `functools`, `collections`, `operator`, `copy`, `typing`, `abc`, `gc`, `asyncio`, `pkgutil`, `importlib.resources`, `__future__`.

## Python 3.12–3.14 Sözdizimi Kapsamı (CPython Uyumluluğu)

- Jeneratörler (`yield`, `yield from`, generator expressions `(x*x for x in ...)`), `next()`, `iter()`
- Closure ve `nonlocal` (`CellObj`), çalışma zamanında değerlendirilen dinamik varsayılan argümanlar (`def f(x, y=a+1, acc=[]):`)
- Dekoratörler (`@dec`, `@staticmethod`, `@classmethod`, `@property`)
- Bağlam yöneticileri (`with ... as ...:`, `open()`)
- Tam PEP 634 yapısal örüntü eşleme (`match` / `case` — literal, wildcard `_`, capture, `|` OR, `as` pattern, yıldızlı dizi `[head, *tail]`, `**rest` sözlük, noktalı değer `Color.RED`, sınıf anahtar kelimeleri `Pt(x=px, y=py)`, guard `if`)
- PEP 695 tür takma adları (`type Point = tuple[int, int]`, `type Pair[T] = tuple[T, T]`) ve PEP 585 jenerik indeksleme (`list[int]`, `tuple[int, int]`)
- PEP 701 f-string'ler (`f"{x=}"`, `f"{name!r}"`, `f"{name!s}"`, `f"{x:.2f}"`, iç içe aynı tırnak `f"{d["key"]}"`, bitişik string birleştirme `"a" f"{b}"`), sekizlik kaçışlar (`\101`), `%` formatlama
- Karmaşık sayılar (`3+4j`, `complex()`, `.real`, `.imag`, `.conjugate()`, `abs()`), `slice()`, dilim atama ve silme (`a[1:3] = [...]`, `del a[1:3]`, `del obj.attr`)
- Walrus (`:=`), zincirli atama (`a = b = c = 0`), yıldızlı açılım (`a, *mid, b = seq`, `return 1, *xs, 4`, `{*s1, *s2}`, `{**d1, **d2}`), `*args` / `**kwargs` tanım ve çağrıları, tek satır `;` ifadeleri, `...` (`Ellipsis`)
- Kümeler (`{1, 2, 3}`), liste/küme/sözlük/çoklu-`for` kavrayışları, `bytes` (`b"..."`)
- `for ... else:`, `while ... else:`, `try ... except (A, B) ... else ... finally:`, `except*`
- `async def` / `await` (`asyncio.run`)
- Çoklu kalıtım (`class C(A, B):`), `super()`, dunder metotlar (`__str__`, `__repr__`, `__len__`, `__add__`, `__sub__`, `__mul__`, `__truediv__`, `__eq__`, `__lt__`, `__getitem__`, `__setitem__`, `__iter__`, `__next__`, `__call__`, `__enter__`, `__exit__`)

## Derleme ve Doğrulama

```bash
# Release
cmake -B build-release -G Ninja -DCMAKE_CXX_COMPILER=/usr/bin/g++ -DCMAKE_BUILD_TYPE=Release
cmake --build build-release

# Sanitizer (Clang ASan + UBSan + LeakSanitizer)
cmake -B build-san -G Ninja -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_BUILD_TYPE=Debug -DPYSAFE_SANITIZERS=ON
cmake --build build-san

# Tüm doğrulamalar (CPython karşılaştırması, stdlib, pip, .psbc, .elf, ASan/UBSan)
./tests/run_tests.sh

# Performans karşılaştırması
./benchmarks/run_bench.sh
```
