import argparse
import concurrent.futures
import itertools
import json
import os
import random
import select
import signal
import threading
import subprocess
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
    b'xs = [1.0,2.0,-3.0]\nprint(sum(xs, split 4, reassociate), xs[::-1].sum(split(2), reassociate))',
    b'xs = [1,2,3,4]\npeel(2) unroll(3) for x in xs { if x == 2 { continue }; print(x) }',
    b'xs = [1,2,3,4]\nt = 0\ninterleave(3) for x in xs[::-1] { t += x * x }\nprint(t)',
    b'inline f(int x) { apply (alloc = arena) { return [str(x),str(x+1)].len() } }\nprint(f(2))',
    b'ebx int x = 5\nr12d int y = 3\nrelease x\nsaved0 int z = x + y\nprint(x,y,z)',
    b'xs = [1,2,3]\ny = xs[::-1]\nstream(y[-1], 6)\nprint(xs, y)',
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
            client = subprocess.Popen([self.driver], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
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


def exec_compiler(folder):
    result = subprocess.run([QS, "build", "--no-cache"], cwd=folder, capture_output=True, timeout=8)
    return result.returncode, result.stderr


def check(case, compiler=exec_compiler):
    index, code = case
    with tempfile.TemporaryDirectory() as scratch:
        folder = Path(scratch) / "case"
        folder.mkdir()
        (folder / "main.q").write_bytes(code)
        status, diagnostics = compiler(folder)
        if status not in (0, 1) or b"Sanitizer" in diagnostics or b"runtime error:" in diagnostics:
            raise AssertionError((index, code[:300], status, diagnostics[:1500]))
        if (Path(folder) / "main").exists() != (status == 0):
            raise AssertionError((index, "wrong output publication"))
        return status


def cases(count, start=0, include_depth=True):
    for i in range(start, start + count):
        yield i, mutate(i)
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


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cases", type=int, default=2000)
    parser.add_argument("--start", type=int, default=0, help="first deterministic mutation index")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--mutations-only", action="store_true", help="run a deterministic mutation window without repeating depth fixtures")
    parser.add_argument("--plan", action="store_true", help="report exact mutation and depth fixture counts without compiling")
    parser.add_argument("--fork-driver", type=Path, help="sanitizer test driver; each case still forks a clean compiler")
    parser.add_argument("--results", type=Path, help="write per-case exit statuses in deterministic order")
    args = parser.parse_args()
    if args.start < 0 or args.cases < 0 or args.jobs < 1:
        parser.error("start and case count must be nonnegative; jobs must be positive")
    if args.plan:
        print(json.dumps({"mutations": args.cases, "depth": 0 if args.mutations_only else sum(1 for _ in cases(0))}))
        raise SystemExit(0)
    inputs = cases(args.cases, args.start, not args.mutations_only)
    if args.fork_driver:
        with ForkCompiler(args.fork_driver) as compiler:
            results = run_cases(inputs, args.jobs, compiler)
    else:
        results = run_cases(inputs, args.jobs)
    if args.results:
        args.results.write_bytes(bytes(results))
    print(f"{len(results)} mutation and depth cases, {sum(results)} safely rejected")
