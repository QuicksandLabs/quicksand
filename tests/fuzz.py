import argparse
import concurrent.futures
import itertools
import hashlib
import json
import os
import platform
import resource
import random
import select
import signal
import threading
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
QS = Path(os.environ.get("QS", ROOT / "qs")).resolve()
SEEDS = [path.read_bytes() for path in sorted((ROOT / "tests/examples").rglob("*.q"))]
SEEDS += [
    b'lemma same(int x) ensures x==x { by omega }\nassert 1==1 by same(1)',
    b'lemma narrow(int8 x) ensures (int)x*(int)x>=0 { by decide }',
    b'lemma order(int a,int b) requires a<b ensures a<=b { have a!=b by omega; by auto }',
    b'f(int n) { if n>0 { assert n-1<n by linarith }; return n }\nprint(f(8))',
    b'd = {"hi": 2, "qq": 3}\nd["hi"] += 9\nprint(d, "qq" in d, d.pop("hi"))',
    b's = {i*i for i in 1..12}\ns.discard(100)\nprint(s.union({3, 9}))',
    b'f = FlatDict(str,int)()\nf["hey"] = 42\nfor k,v in f.items() { f[k] = v+1 }\nprint(f.get("hey") ?? 0)',
    b'dict(int,list(list(str))) d = {1:[["a"]]}\nd[1][0].append("w")\nprint(d[1])',
    b'a = [[1, 2], [3]]\nb = copy(a)\na[-1].extend(a[0])\na[0][0] += 3\nprint(a, b)',
    b'list(list(int)) a = [[], [1]]\nfor row in a { row.append(4); for cell in row { cell++ } }\nprint(a)',
    b'generic T\nT panic pick(list(list(T)) a) { return a[0][0] }\nprint(pick([[4]]))',
    b'list(list(utf16)) x = [["Hi"]]\nx[0][0] = "Hello"\nprint(f"{x}", x[0].join(""))',
    b'growable(utf16) s = "a\\u{1f600}"\ns[1] = 0xd800\ns += s\nprint(s[:3], s.count("a"))',
    b'edit(x) { x[0] = 65; return x }\npass_it(y) { return edit(y) }\nprint(pass_it(copy("abc")))',
    b'let mutable(utf8) s = "\\xc3\\xa9"\nfor c in s { c++ }\nprint(s)',
    b'raw = read_line(stdin)\nw = utf16(raw)\nprint(w.replace("a","b"), w.len(), utf8(w))',
    b'xs = [utf16("a"), utf16("b")]\nxs.sort()\nprint(xs.join(""))',
    b'int panic f(int x) { return x * x }\nprint(f(1))',
    b'twice(f, x) { return f(f(x)) }\ng = (int v) { return v * 2 }\nprint(twice(g, 3), (() { return 1 })())',
    b'adder(k) { return (v) { return v + k } }\nstep = 2\nprint(adder(3)(4), (() { return step * 5 })())',
    b'let x = [1,2,3]\nprint(x[-1::2], x[:])',
    b'match none ?? 3 { ok(x) => print(x) none => return }',
    b'print(f"hi {1 + 2} {{ }} {f"{3}"}")',
    b'xs = ["a","b"]\nfor x in xs { x = x.upper() }\nprint(xs)',
    b'if true { print(1) } else { panic("never") }',
    b'x = [2 * n for n in 0..9 if n < 4]\nprint(x)',
    b'foo(x, y=9) { return x if x > y else y }\nprint(foo(11))',
    b'struct A { str s; list(str) words }\nx = A("hi", ["a"])\nprint(x.s, x.words)',
    b'let (a,b) = ("hello", 42)\nprint((a,b).1)',
    b'int panic f(int x) requires x > 0 ensures result > old(x) { return x + 1 }\nf(1)',
    b'prove assert 1 < 2\nassert every n in 0..3: n >= 0',
    b'for i in 0..100 bound(100) { if i % 3 == 0 { continue }; print(i) }',
    b'print(floordiv(-7, 2), 7 % 2)',
    b'x = 4\na = isel(lea) x*9\nb = isel(shift) x*8\nprint(isel(cmov) a if x > 0 else b)',
    b'f(int64 x) {isel {prefer:[lea,bmi2],avoid:[div]} {return floordiv(x,-9)+(x>>2)}}\nprint(f(-17))',
    b'encoding(ymm) {encoding(vex) {x = double4(2,0,3,1); print(sqrt(x*x).sum())}}',
    b'section .entry exec align=64 { opt(size) f(int n) {return n*3} }\nprint(f(7))',
    b'cold x(int n){return n}\nhot use(int n) opt(size) {return x(n+3)}\nprint(use(2))',
    b'dispatch(avx512vl,default) {comptime if target.vector.bytes>16 {encoding(evex) {print(float4(1,2,3,4))}}}',
    b'union U { A(int x); B(str v); C() }\nmatch A(1) { A(x) => print(x) B(_) | C() => {} }',
    b'int8 union U { A() = -5; B(uint8 n) = 7 }\nprint(A() == B(0), sizeof(U))',
    b'union U { A(int n) }\nunion V { B(U u) }\nprint(match B(A(3)) { B(A(n)) => n })',
    b'dyn class A { f() {return 1} }\nclass B extends A {}\ng(dyn A a) {return a.f()}\nprint(g(B()))',
    b'linear(fail=end) struct X { str name }\nend(X x) { _ = destruct x }\na = X("abc")\nend(a)',
    b'bits(int x) target(v3, v2, default) { return popcount(x) }\nprint(dispatch(v3, default) { bits(3) })',
    b'f(int n) { start: goto [add,halt][n & 1]\nadd: n += 1; goto start\nhalt: return n }\nprint(f(4))',
    b'int8 union Op { Add() = -1; Sub() = 4 }\ngoto [a,b][Add()]\na: print(1); goto stop\nb: print(2)\nstop:',
    b'inline f(int n) { goto [a,b][n]\na: return 2\nb: return n }\nunroll(2) for i in 0..1 { print(f(i)) }',
    b'f(x,y) {if x==0 {return y};become f(x-1,y+1)}\nprint(f(6,0))',
    b'bool a(int x) {if x<=0{return true};become b(x-1)}\nbool b(int x){become a(x)}\nprint(b(2))',
    b'f(x){become g(x[1:],x[0])}\ng(y,z){return y,z}\nprint(f(["a","b"]))',
    b'struct P{int x;int y}\nf(x,y){scalar p=P(x,y);p.y+=p.x;return p}\nprint(f(1,2).y)',
    b'dataclass P{list(int) xs;str label}\nf(x){scalar p=P([x],"q");return p}\nprint(f(2))',
    b'f(x,y){scalar p=(lo=x,hi=y);return p}\nprint(f(3,4))',
    b'f(n,x){t=0;while n>0 {t+=hoist(x*x);n--};return t}\nprint(f(4,3))',
    b'f(n,b){t=0;unswitch(b) for x in 1..n {if b{t+=x}else{t-=x}};return t}\nprint(f(3,true))',
    b'f(n,b,x){t=0;unswitch(b) unroll(3) for i in 1..n{v=hoist(x*x);if b{t+=v}};return t}\nprint(f(5,true,3))',
    b'apply (cpu = cpu.limit(v2)) { dispatch(avx, default) { print(target.vector.bytes) } }',
    b'test "variants" (dispatch = all_variants) { assert dispatch(fma, default) { fma(1.0, 2.0, 3.0) } == 5.0 }',
    b'inline int panic f(int n) { return n + 3 }\nunroll(4) for i in 1..10 { print(f(i)) }',
    b'noinline k(str s) { return s + "!" }\nunroll(2) while false { print(k("hello")) }',
    b'xs = [1,2,3,4]\nt = 0\nunroll(3) for x in xs { t += x }\nprint(t)',
    b'xs = [1.0,2.0,-3.0]\nprint(sum(xs, split 4, reassociate), xs[1:].sum(split(2), reassociate))',
    b'xs = [1,2,3,4]\npeel(2) unroll(3) for x in xs { if x == 2 { continue }; print(x) }',
    b'xs = [1,2,3,4]\nt = 0\ninterleave(3) for x in xs[1:] { t += x * x }\nprint(t)',
    b'inline f(int x) { apply (alloc = arena) { return [str(x),str(x+1)].len() } }\nprint(f(2))',
    b'ebx int x = 5\nr12d int y = 3\nrelease x\nsaved0 int z = x + y\nprint(x,y,z)',
    b'xs = [1,2,3]\ny = xs[1:]\nstream(y[-1], 6)\nprint(xs, y)',
    b'v = float16(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16)\nprint(select(v < 3, v, -v).sum())',
    b'dispatch(v4,default) { x = double8(1,2,3,4,5,6,7,8); print(fma(x,x,x).sum()) }',
    b'inline pick(int i) { temp1 int x = i; if i<0 { release x; return x }; return x+1 }\n'
    b'saved2 int total = 0\nunroll(2) for k in -2..3 { total += pick(k) }\nprint(total)',
    b'linear(fail=end) struct X { str name }\nend(X x) { _ = destruct x }\n'
    b'inline f() { a = X("abc"); return err("failed") }\nmatch f() { err(e) => print(e) }',
]
TOKENS = b"if else for in while print ( ) . { } = , ! ++ ; * / / % ? ?? 1 -1 0.0 1e100 0xff".split()
TOKENS += [b"\xff", b"\x00", b"\n", b"\r\n", b"/*", b"*/", b'"', b'"a"', b"'", b"f\"", b"//"]
TOKENS += b"sizeof let mut int str class copy this .0 match ok none err panic => _ +. 0o1".split()
TOKENS += b"growable mutable ascii utf8 utf16 read_line .split .replace .len".split()
TOKENS += b"dispatch target v1 v2 v3 v4 default popcnt prefer cpu unroll inline noinline".split()
TOKENS += b"split reassociate peel interleave stream prefetch".split()
TOKENS += b"isel lea shift cmov bmi2 prefer avoid microcoded div gather".split()
TOKENS += b"encoding ymm vex evex short no_vzeroupper avx512vl".split()
TOKENS += b"opt size hot cold section exec align .entry".split()
TOKENS += b"release ebx r8d r12d r13 arg0 saved3 temp1".split()
TOKENS += b"goto [ ] : start add halt become scalar unswitch hoist".split()


def mutate(index):
    rng = random.Random(index)
    code = rng.choice(SEEDS)
    for _ in range(rng.randint(1, 6)):
        pos = rng.randrange(len(code) + 1)
        length = rng.randrange(0, min(len(code) - pos, 16) + 1)
        token = rng.choice(TOKENS)
        action = rng.randrange(5)
        if action == 0:
            token = b""
        if action == 1:
            token = code[pos:pos + length] * rng.randint(1, 6)
        if action == 2:
            token = rng.randbytes(rng.randrange(1, 5))
        code = code[:pos] + token + code[pos + length:]
    return code


def top_level_items(code):
    items, lines, depth = [], [], 0
    for line in code.split(b"\n"):
        lines.append(line)
        depth += line.count(b"{") - line.count(b"}")
        if depth <= 0:
            items.append(b"\n".join(lines))
            lines, depth = [], 0
    if lines:
        items.append(b"\n".join(lines))
    return items


def test_programs():
    # Program texts written into the Python tests: multi-line string
    # constants that print something. They widen the splice corpus.
    import ast
    found = []
    for path in sorted((ROOT / "tests").glob("test_*.py")):
        for node in ast.walk(ast.parse(path.read_text())):
            if (isinstance(node, ast.Constant) and isinstance(node.value, str) and "\n" in node.value
                    and len(node.value) > 60 and "print(" in node.value):
                found.append(node.value.encode())
    return found


SPLICE_SEEDS = SEEDS


def splice(index):
    # Recombine whole declarations and statements of two seeds, which reaches
    # the checker and code generator far more often than byte mutations do.
    rng = random.Random(f"splice {index}")
    items = top_level_items(rng.choice(SPLICE_SEEDS))
    donor = top_level_items(rng.choice(SPLICE_SEEDS))
    for _ in range(rng.randint(1, 4)):
        action = rng.randrange(5)
        if action == 0 and len(items) > 1:
            del items[rng.randrange(len(items))]
        elif action == 1:
            items.insert(rng.randrange(len(items) + 1), rng.choice(donor))
        elif action == 2 and items:
            items.insert(rng.randrange(len(items) + 1), rng.choice(items))
        elif action == 3 and items:
            at = rng.randrange(len(items))
            lines = items[at].split(b"\n")
            if len(lines) > 2:
                inner = lines[1:-1]
                j = rng.randrange(len(inner))
                choice = rng.randrange(3)
                if choice == 0:
                    del inner[j]
                elif choice == 1:
                    inner.insert(j, rng.choice(inner))
                else:
                    k = rng.randrange(len(inner))
                    inner[j], inner[k] = inner[k], inner[j]
                items[at] = b"\n".join(lines[:1] + inner + lines[-1:])
        elif items:
            at = rng.randrange(len(items))
            lines = rng.choice(donor).split(b"\n")
            if len(lines) > 2 and items[at].count(b"\n") > 1:
                mine = items[at].split(b"\n")
                mine.insert(rng.randrange(1, len(mine)), rng.choice(lines[1:-1]))
                items[at] = b"\n".join(mine)
    return b"\n".join(items)


class ForkCompiler:
    def __init__(self, driver):
        self.driver = Path(driver).resolve()
        self.local = threading.local()
        self.clients = []
        self.lock = threading.Lock()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        failed = False
        for client in self.clients:
            try:
                client.stdin.close()
                client.wait(timeout=1)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                try:
                    os.killpg(client.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                client.wait()
            finally:
                client.stdout.close()
            failed |= client.returncode != 0
        if failed and exc[0] is None:
            raise RuntimeError("fork driver failed during cleanup")

    def __call__(self, folder):
        client = getattr(self.local, "client", None)
        if client is None:
            client = subprocess.Popen([self.driver, *build_arguments()[2:]], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      start_new_session=True)
            self.local.client = client
            with self.lock:
                self.clients.append(client)
        target = os.fsencode(folder)
        if b"\n" in target:
            raise ValueError("fuzz scratch path must not contain a newline")
        client.stdin.write(target + b"\n")
        client.stdin.flush()
        if not select.select([client.stdout], [], [], 10)[0]:
            raise TimeoutError("fork driver did not report a compiler termination")
        response = client.stdout.readline()
        if not response:
            raise RuntimeError("fork driver exited before reporting compiler termination")
        try:
            code = int(response)
        except ValueError as error:
            raise RuntimeError("invalid fork driver response") from error
        log = Path(folder).parent / ".fuzz-diagnostics"
        return code, log.read_bytes() if log.is_file() else b""


BUILD_TARGET = None


def build_arguments():
    return ["build", "--no-cache"] + ([f"--target={BUILD_TARGET}"] if BUILD_TARGET else [])


def exec_compiler(folder):
    result = subprocess.run([QS, *build_arguments()], cwd=folder, capture_output=True, timeout=8)
    return result.returncode, result.stderr


def unsafe(status, diagnostics):
    return status not in (0, 1) or b"Sanitizer" in diagnostics or b"runtime error:" in diagnostics


class InProcessCompiler(ForkCompiler):
    # One persistent compiler per worker thread. A case that crashes it, times
    # out or looks unsafe is rerun in a fresh process, which decides the
    # outcome; every audit-th case is also rerun to catch state kept between
    # cases. A disagreement with the fresh process is a failure of its own.
    def __init__(self, driver, audit=64, repeat=False):
        super().__init__(driver)
        self.audit = audit
        self.repeat = repeat
        self.count = itertools.count()

    def discard(self):
        client = getattr(self.local, "client", None)
        if client is None:
            return None
        self.local.client = None
        with self.lock:
            self.clients.remove(client)
        ended = client.poll()
        try:
            os.killpg(client.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        client.wait()
        client.stdin.close()
        client.stdout.close()
        return ended

    def fresh(self, folder):
        (Path(folder) / "main").unlink(missing_ok=True)
        return exec_compiler(folder)

    def __call__(self, folder):
        try:
            status, diagnostics = super().__call__(folder)
        except (RuntimeError, TimeoutError, BrokenPipeError) as lost:
            status, diagnostics = None, str(lost).encode()
        if status is None or unsafe(status, diagnostics):
            ended = self.discard()
            source = (Path(folder) / "main.q").read_bytes()
            again, expected = self.fresh(folder)
            if not unsafe(again, expected):
                raise AssertionError(("in-process compiler failed where a fresh process did not", source[:300],
                                      hashlib.sha256(source).hexdigest(), status, ended, again, diagnostics[:800]))
            return again, expected
        if self.repeat:
            published = (Path(folder) / "main").exists()
            (Path(folder) / "main").unlink(missing_ok=True)
            try:
                again = super().__call__(folder)
            except (RuntimeError, TimeoutError, BrokenPipeError) as lost:
                again = (None, str(lost).encode())
            if again != (status, diagnostics) or (Path(folder) / "main").exists() != published:
                ended = self.discard()
                source = (Path(folder) / "main.q").read_bytes()
                raise AssertionError(("compiling the same program twice in one process differed", source[:300],
                                      status, again[0], ended, diagnostics[:400], again[1][:800]))
        if self.audit and next(self.count) % self.audit == 0:
            published = (Path(folder) / "main").exists()
            again, expected = self.fresh(folder)
            if (again, expected, (Path(folder) / "main").exists()) != (status, diagnostics, published):
                raise AssertionError(("compiler state kept between in-process cases", folder.name,
                                      status, again, diagnostics[:800], expected[:800]))
        return status, diagnostics


RUN_PROGRAMS = False


def run_program(folder):
    # A compiled program may panic, which exits with status 1, or loop until
    # the limit. Any other death by signal is a fault in the generated code.
    try:
        result = subprocess.run(["./main"], cwd=folder, stdin=subprocess.DEVNULL, capture_output=True,
                                timeout=2, env={"PATH": "/usr/bin:/bin"})
    except subprocess.TimeoutExpired:
        return None
    return result.returncode, result.stderr


CROSS_TARGETS = ()
CROSS_COMPILER = None
# Words that suggest output which may rightly differ between runs or between
# targets: clocks, threads, addresses, and stack and heap limits, which are
# measured against each target's own frames and allocator.
NONDETERMINISTIC = (b"rand", b"time", b"thread", b"parallel", b"clock", b"now", b"sleep", b"spawn", b"atomic",
                    b"env", b"args", b"pid", b"address", b"cpu", b"dispatch", b"target", b"stack(", b"heap(",
                    b"sizeof", b"memory")


def cross_outcome(folder, target):
    # Build the same program for another target with the ordinary compiler
    # and run it under user-mode emulation. A refusal there is not a fault.
    image = Path(folder) / f"main-{target}"
    build = subprocess.run([CROSS_COMPILER, "build", "--no-cache", f"--target={target}", "-o", str(image), "main.q"],
                           cwd=folder, capture_output=True, timeout=20)
    if build.returncode != 0:
        if unsafe(build.returncode, build.stderr):
            return ("compiler failed", build.returncode, build.stderr[:800])
        return None
    try:
        result = subprocess.run([f"qemu-{target}", str(image)], cwd=folder, stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=10, env={"PATH": "/usr/bin:/bin"})
    except subprocess.TimeoutExpired:
        return None
    return result.returncode, result.stdout


def check(case, compiler=exec_compiler):
    index, code = case
    with tempfile.TemporaryDirectory() as scratch:
        folder = Path(scratch) / "case"
        folder.mkdir()
        (folder / "main.q").write_bytes(code)
        status, diagnostics = compiler(folder)
        if unsafe(status, diagnostics):
            raise AssertionError((index, code[:300], status, diagnostics[:1500]))
        if (Path(folder) / "main").exists() != (status == 0):
            raise AssertionError((index, "wrong output publication"))
        if RUN_PROGRAMS and status == 0:
            ran = run_program(folder)
            if ran and ran[0] < 0:
                raise AssertionError((index, code[:300], "compiled program died by signal", -ran[0], ran[1][:800]))
            if ran and CROSS_TARGETS and not any(word in code for word in NONDETERMINISTIC):
                native = subprocess.run(["./main"], cwd=folder, stdin=subprocess.DEVNULL, capture_output=True,
                                        timeout=4, env={"PATH": "/usr/bin:/bin"})
                for target in CROSS_TARGETS:
                    other = cross_outcome(folder, target)
                    if other is not None and other != (native.returncode, native.stdout):
                        raise AssertionError((index, code[:300], f"{target} differs from x86-64",
                                              (native.returncode, native.stdout[:400]), str(other)[:600]))
        return status


def cases(count, start=0, include_depth=True, spliced=False):
    for i in range(start, start + count):
        yield i, splice(i) if spliced else mutate(i)
    if not include_depth:
        return
    for prefix, suffix in [
        (b"(", b")"), (b"!", b""), (b'print(f"{', b'}")'),
        (b"if true {", b"}"), (b"[", b"]"), (b"1 + ", b""),
        (b"1 ?? ", b""), (b"1 if true else ", b""), (b"/*", b"*/")
    ]:
        yield prefix, prefix * 4096 + b"1" + suffix * 4096
    yield "nested calls", b"".join(
        f"f{i}() {{return {'! ' * 120}f{i+1}()}}\n".encode() for i in range(120)
    ) + b"f120() {return false}"
    yield "comment", b"/*" + b"*" * 1000000
    yield "literal", b'print("' + b"q" * 1000000 + b'")'
    yield "arguments", b"print(" + b"1," * 3000 + b")"
    yield "unicode", b'print("' + b"\xef\xbf\xbf" * 200000 + b'")'
    yield "chain", b"print(" + b"0 < " * 100000 + b"1)"
    yield "defaults", b"f(x=f()) { return x }\nf()"
    yield "recursion", b"".join(
        f"f{i}() {{ return f{i+1}() }}\n".encode() for i in range(500)
    )


def run_cases(inputs, jobs, compiler=exec_compiler):
    if jobs == 1:
        return [check(case, compiler) for case in inputs]
    pending = iter(inputs)
    outcomes = []
    pool = concurrent.futures.ThreadPoolExecutor(jobs)
    try:
        while batch := list(itertools.islice(pending, 128 * jobs)):
            outcomes.extend(pool.map(lambda case: check(case, compiler), batch))
        return outcomes
    finally:
        # Do not submit the remainder of a corpus after finding a failure.
        pool.shutdown(wait=True, cancel_futures=True)


FUZZ_CACHE_TAG = b"QSFUZZ1"


def hash_file(path):
    with Path(path).open("rb") as source:
        h = hashlib.sha256()
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            h.update(chunk)
        return h.hexdigest()


def fuzz_cache_identity(driver=None):
    # Only the executable actually running each fresh compiler process counts.
    # Keep the cache local and sensitive to its sanitizer/host environment;
    # per-case scratch directories are deliberately fresh, not cache inputs.
    artifact = Path(driver).resolve() if driver else QS
    names = ("ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS", "LD_LIBRARY_PATH", "LD_PRELOAD", "PATH",
             "LANG", "LC_ALL", "LC_CTYPE", "HOME", "PYTHONHASHSEED")
    limits = (resource.RLIMIT_STACK, resource.RLIMIT_AS, resource.RLIMIT_DATA, resource.RLIMIT_NOFILE)
    cpuinfo = Path("/proc/cpuinfo")
    cpu = cpuinfo.read_text(errors="replace").splitlines() if cpuinfo.is_file() else []
    cpu = sorted(set(line for line in cpu if line.startswith(("flags", "model name", "Features", "CPU architecture"))))
    # Hash the actual linked DSOs, not only the version label of libc.  The
    # cache is for locally built release artifacts; do not inspect unrelated
    # executable files.
    linked = subprocess.check_output(["ldd", str(artifact)], text=True)
    libraries = {}
    for line in linked.splitlines():
        target = line.split("=>", 1)[-1].strip().split(" ", 1)[0]
        if target.startswith("/"):
            libraries[target] = hash_file(target)
        elif "not found" in line:
            raise RuntimeError("missing linked fuzz driver dependency")
    identity = {"mode": "fork" if driver else "exec", "artifact": hash_file(artifact),
                "libraries": libraries,
                "harness": hash_file(__file__), "python": sys.version, "host": tuple(os.uname()),
                "libc": platform.libc_ver(), "cpu": cpu, "affinity": sorted(os.sched_getaffinity(0)),
                "limits": [resource.getrlimit(limit) for limit in limits],
                "environment": {name: os.environ.get(name) for name in names}}
    return json.dumps(identity, sort_keys=True, separators=(",", ":")).encode()


def cacheable_fuzz_case(index, code):
    # Depth cases and any case which even looks like it could read external
    # source, use an external interface or evaluate outside the fresh folder
    # are always rerun. The usual full gate omits this optional cache.
    outside = (b"#", b"import", b"extern", b"include", b"comptime", b"trial", b"notebook",
               b"context", b"file", b"process", b"load", b"open", b"env", b"system", b"@",
               b"../", b"/tmp/", b"/home/")
    lower = code.lower()
    return isinstance(index, int) and not any(word in lower for word in outside)


def fuzz_cache_key(inputs, identity):
    h = hashlib.sha256(FUZZ_CACHE_TAG + len(identity).to_bytes(8, "little") + identity)
    for index, code in inputs:
        name = repr(index).encode()
        h.update(len(name).to_bytes(8, "little")); h.update(name)
        h.update(len(code).to_bytes(8, "little")); h.update(code)
    return h.hexdigest()


def read_cached_outcomes(path, key, count):
    try:
        entry = path.read_bytes()
    except FileNotFoundError:
        return None
    prefix = FUZZ_CACHE_TAG + bytes.fromhex(key)
    vector = entry[len(prefix) + 32:]
    if (not entry.startswith(prefix) or len(vector) != count or any(status not in (0, 1) for status in vector)
            or entry[len(prefix):len(prefix) + 32] != hashlib.sha256(vector).digest()):
        return None
    return vector


def cached_run_cases(inputs, jobs, compiler, cache_dir, identity):
    # Check exact mutated bytes, not just seed indices. An interrupted or
    # failed batch never becomes reusable; write only after the ordinary
    # process-isolated safety checks and complete ordered status vector pass.
    inputs = list(inputs)
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    key = fuzz_cache_key(inputs, identity)
    entry = cache_dir / (key + ".bin")
    previous = read_cached_outcomes(entry, key, len(inputs))
    reuse = [previous is not None and cacheable_fuzz_case(index, code) for index, code in inputs]
    if previous is not None and all(reuse):
        return list(previous), len(reuse), key
    pending = (case for case, cached in zip(inputs, reuse) if not cached)
    fresh = iter(run_cases(pending, jobs, compiler))
    results = [previous[j] if cached else next(fresh) for j, cached in enumerate(reuse)]
    vector = bytes(results)
    payload = FUZZ_CACHE_TAG + bytes.fromhex(key) + hashlib.sha256(vector).digest() + vector
    with tempfile.NamedTemporaryFile(dir=cache_dir, prefix=".fuzz-evidence-", delete=False) as output:
        tmp = Path(output.name)
        output.write(payload)
    try:
        os.replace(tmp, entry)
    finally:
        tmp.unlink(missing_ok=True)
    return results, sum(reuse), key


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cases", type=int, default=2000)
    parser.add_argument("--start", type=int, default=0, help="first deterministic mutation index")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--mutations-only", action="store_true", help="run a deterministic mutation window without repeating depth fixtures")
    parser.add_argument("--run", action="store_true", help="also run each program that compiles, and fail if it dies by a signal")
    parser.add_argument("--cross", default="", help="with --run, also build each program for these comma-separated targets with the ordinary compiler (QS_CROSS, default ./qs), run it under qemu and require the same output and status")
    parser.add_argument("--test-seeds", action="store_true", help="with --splice, also draw from the program texts in tests/test_*.py")
    parser.add_argument("--target", help="build every case for this target instead of the host; with --run, only native builds run")
    parser.add_argument("--repeat", action="store_true", help="with --inproc-driver, compile every case twice in a row in the same process and require the same result")
    parser.add_argument("--seeds", action="store_true", help="check the seeds themselves (with --test-seeds, the test programs too) instead of mutations")
    parser.add_argument("--splice", action="store_true", help="recombine whole declarations and statements of two seeds instead of mutating bytes")
    parser.add_argument("--plan", action="store_true", help="report exact mutation and depth fixture counts without compiling")
    parser.add_argument("--fork-driver", type=Path, help="sanitizer test driver; each case still forks a clean compiler")
    parser.add_argument("--inproc-driver", type=Path, help="test driver that compiles every case in one long-lived process; failures are confirmed in a fresh process")
    parser.add_argument("--audit", type=int, default=64, help="with --inproc-driver, also rerun every audit-th case in a fresh process and require the same result (0 turns this off)")
    parser.add_argument("--results", type=Path, help="write per-case exit statuses in deterministic order")
    parser.add_argument("--cache-dir", type=Path, help="optionally reuse exact same-artifact self-contained fuzz evidence; external-looking and depth cases rerun")
    args = parser.parse_args()
    if args.start < 0 or args.cases < 0 or args.jobs < 1:
        parser.error("start and case count must be nonnegative; jobs must be positive")
    if args.plan:
        print(json.dumps({"mutations": args.cases, "depth": 0 if args.mutations_only else sum(1 for _ in cases(0))}))
        raise SystemExit(0)
    RUN_PROGRAMS = args.run
    BUILD_TARGET = args.target
    if args.target and (args.run or args.fork_driver):
        parser.error("--target builds for another target; it does not run programs or use the fork driver")
    if args.test_seeds:
        SPLICE_SEEDS = SEEDS + test_programs()
    CROSS_TARGETS = tuple(target for target in args.cross.split(",") if target)
    CROSS_COMPILER = str(Path(os.environ.get("QS_CROSS", ROOT / "qs")).resolve())
    if CROSS_TARGETS and not args.run:
        parser.error("--cross compares program runs; add --run")
    inputs = cases(args.cases, args.start, not args.mutations_only, args.splice)
    if args.seeds:
        inputs = list(enumerate(SPLICE_SEEDS))
    def execute(compiler):
        if args.cache_dir is None:
            return run_cases(inputs, args.jobs, compiler)
        results, reused, key = cached_run_cases(inputs, args.jobs, compiler, args.cache_dir,
                                               fuzz_cache_identity(args.fork_driver))
        print(f"fuzz evidence {key}: {reused} exact cached, {len(results)-reused} fresh cases")
        return results
    if args.fork_driver and args.inproc_driver:
        parser.error("choose one of --fork-driver and --inproc-driver")
    if args.inproc_driver and args.cache_dir is not None:
        parser.error("in-process results are not fresh-process evidence; do not cache them")
    if args.inproc_driver:
        with InProcessCompiler(args.inproc_driver, args.audit, args.repeat) as compiler:
            results = execute(compiler)
    elif args.fork_driver:
        with ForkCompiler(args.fork_driver) as compiler:
            results = execute(compiler)
    else:
        results = execute(exec_compiler)
    if args.results:
        args.results.write_bytes(bytes(results))
    print(f"{len(results)} mutation and depth cases, {sum(results)} safely rejected")
