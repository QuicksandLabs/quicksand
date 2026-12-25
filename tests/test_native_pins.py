import os
import random
import re
import shutil
import subprocess

from support import CompilerCase


class NativeRegisterPins(CompilerCase):
    def test_each_register_width_and_role(self):
        groups = [
            ("arg0", "dil di edi rdi"),
            ("arg4", "r8b r8w r8d r8"),
            ("arg5", "r9b r9w r9d r9"),
            ("temp0", "r10b r10w r10d r10"),
            ("temp1", "r11b r11w r11d r11"),
            (None, "bpl bp ebp rbp"),
            ("saved0", "bl bx ebx rbx"),
            ("saved1", "r12b r12w r12d r12"),
            ("saved2", "r13b r13w r13d r13"),
            ("saved3", "r14b r14w r14d r14"),
            ("saved4", "r15b r15w r15d r15"),
        ]
        for signed in [False, True]:
            program = []
            expected = []
            bindings = []
            for j, (role, names) in enumerate(groups):
                for index, name in enumerate(names.split()):
                    bits = 8 << index
                    ty = f"{'' if signed else 'u'}int{bits}"
                    initial = -(1 << (bits - 1)) if signed else (1 << bits) - 2
                    label = f"p{j}v{bits}"
                    program += [f"{name} {ty} {label} = {initial}", f"{label}++",
                                f"print({label})", f"release {label}"]
                    expected.append(str(initial + 1))
                    if role:
                        program += [f"{role} {ty} {label} = {label} - 1", f"print({label})", f"release {label}"]
                        bindings.append(f"pin {role} to {name}")
                        expected.append(str(initial))
            with self.subTest(signed=signed):
                self.output("\n".join(program), "\n".join(expected) + "\n")
                report = self.command("lower").stdout.decode()
                for binding in bindings:
                    self.assertIn(binding, report)
        self.output("dil bool b = true\nprint(!b)\nrelease b\narg0 bool c = b\nprint(c)", "false\ntrue\n")

    def test_call_site_saves_are_scoped(self):
        source = """
noinline twice(int n) { return n * 2 }
go(int x) {
    temp1 int k = x
    a = twice(k)
    release k
    b = twice(a)
    return a + b + k
}
print(go(-13))
"""
        self.output(source, "-91\n")
        code = self.command("build", "--target=v1", "--asm").stdout.decode()
        spills = re.findall(r"mov qword (\[rbx[^\]]*\]), r11\b", code)
        reloads = re.findall(r"mov r11, qword (\[rbx[^\]]*\])", code)
        homes = set(spills).intersection(reloads)
        self.assertEqual(len(homes), 1)
        home = homes.pop()
        self.assertEqual((spills.count(home), reloads.count(home)), (1, 1))

    def test_live_across_calls_and_output(self):
        code = """
noinline step(wrap int n) { return n * 1664525 + 1013904223 }
kernel(int n, wrap int x) {
    arg0 wrap int a = x
    arg4 wrap int b = x - 7
    arg5 wrap int c = x + 19
    temp0 wrap int d = -x
    temp1 wrap int e = b ^ c
    ebp wrap int f = a + b
    saved3 wrap int g = c - 2
    saved4 wrap int h = f * g
    for i in 1..n {
        a = step(a + h)
        b += step(c) ^ d
        c = (a - e) * (b + g)
        d = f + g * c
        e = step(h ^ e)
        f = c - step(d)
        g = step(e) + b
        h = a + step(f + g)
        print(a,b,c,d,e,f,g,h)
    }
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ h
}
"""
        expected = []

        def wrap(x):
            return (x + (1 << 31)) % (1 << 32) - (1 << 31)

        def step(x):
            return wrap(x * 1664525 + 1013904223)

        rng = random.Random(17220)
        for n in range(18):
            x = rng.randint(-2147483648, 2147483647)
            code += f"print(kernel({n}, {x}))\n"
            a, b, c, d = x, wrap(x - 7), wrap(x + 19), wrap(-x)
            e, f, g = b ^ c, wrap(a + b), wrap(c - 2)
            h = wrap(f * g)
            for _ in range(n):
                a = step(a + h)
                b = wrap(b + (step(c) ^ d))
                c = wrap((a - e) * (b + g))
                d = wrap(f + g * c)
                e = step(h ^ e)
                f = wrap(c - step(d))
                g = wrap(step(e) + b)
                h = wrap(a + step(f + g))
                expected.append(f"{a} {b} {c} {d} {e} {f} {g} {h}")
            expected.append(str(a ^ b ^ c ^ d ^ e ^ f ^ g ^ h))
        result = "\n".join(expected) + "\n"
        self.output(code, result)
        self.output(code + "\nprint([1])", result + "[1]\n")

    def test_cold_helpers_and_catches(self):
        self.output("""
double_value(int x) { return x * 2 }
inline helper(int x) {
    saved3 int i = x + 7
    if x < 0 { return i }
    return i * 2
}
check(int n) {
    arg0 int a = n
    temp0 int b = 0
    saved4 wrap int c = 78125
    list(int) xs = []
    for k in 1..500 {
        b += a
        xs.append(b)
        c ^= (wrap int) b
    }
    ys = xs[:]
    ys[10] = b
    x = helper(a)
    print(a,b,c,x,xs[10],ys[10])
    if unlikely n < 0 { release a; temp1 int aa = a; print(aa) } else { release a }
    arg0 int d = n * 7
    print(d,xs.len(),b,a)
    match double_value(2147483647) { panic(e) => print(e, c) }
    match a + 2147483647 { panic(e) => print(e,c) }
    print(d,b,c,a)
    return d
}
print(check(12), check(-12))
""", "12 6000 77357 38 132 6000\n84 500 6000 12\nIntegerOverflow 77357\nIntegerOverflow 77357\n"
     "84 6000 77357 12\n-12 -6000 76285 -5 -132 -6000\n-12\n-84 500 -6000 -12\n"
     "IntegerOverflow 76285\n-84 -6000 76285 -12\n84 -84\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)

    def test_unique_whole_text_calls_and_copies_under_scalar_pins(self):
        program = """
noinline make(str a,str b) {return a+":"+b}
noinline relay(str a,str b) {return make(a,b)}
noinline inspect(str value) {return value.len()}
"""
        # Every allocatable pin, including caller-saved argument registers
        # and registers used by full native frame setup and teardown.
        names = ("arg0", "arg4", "arg5", "temp0", "temp1", "ebp",
                 "ebx", "saved1", "saved2", "saved3", "saved4")
        for index, name in enumerate(names):
            program += f"""
noinline work{index}(int n) {{
    {name} int keep=n
    text=relay("ab","cd")
    saved=copy(text)
    text+="!"
    print(text,saved,inspect(text),keep,sep="|")
    release keep
    return keep
}}
print(work{index}({index+23}))
"""
        self.source(program)
        expected = "".join(f"ab:cd!|ab:cd|6|{i+23}\n{i+23}\n" for i in range(len(names))).encode()
        for target in ("--target=v1", "--target=v3"):
            self.assertEqual(self.command("run", target).stdout, expected)
            report = self.command("lower", target).stdout
            self.assertIn(b"whole-text result, statically unique result owner", report)
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for helper in (b"<rt_move_unique_whole_text>", b"<rt_unique_clone_native_text>",
                           b"<rt_unique_extend_whole>", b"<rt_drop_unique_whole_text>"):
                self.assertIn(helper, asm)
            for helper in (b"<rt_copy_whole_text>", b"<rt_move_whole_text>", b"<rt_drop_whole_text>"):
                self.assertNotIn(helper, asm)
            cold = (self.work / "main").read_bytes()
            self.command("build", target)
            self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_pinned_unique_string_owners_on_clone_and_growth_failure(self):
        self.source("""
noinline join(str a,str b) {return a+b}
noinline work(bool big) {
    temp0 int keep=23
    saved3 int other=91
    text=join("abcd","efgh")
    saved=copy(text)
    if big {text+="abcdefghijklmnopqrstuvwxyz0123456789"} else {text+="!"}
    print(text,saved,keep,other,sep="|")
    return keep+other
}
small() heap(32) {
    match work(false) {ok(v)=>print(v);err(e)=>print(e)}
}
large() heap(64) {
    match work(true) {ok(v)=>print(v);err(e)=>print(e)}
    match work(false) {ok(v)=>print(v);err(e)=>print(e)}
}
small()
large()
""")
        self.assertEqual(self.command("run").stdout,
                         b"OutOfMemory\nOutOfMemory\nabcdefgh!|abcdefgh|23|91\n114\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_unique_clone_native_text>", b"<rt_unique_extend_whole>",
                       b"<rt_drop_unique_whole_text>"):
            self.assertIn(helper, asm)
        for helper in (b"<rt_copy_whole_text>", b"<rt_move_whole_text>", b"<rt_drop_whole_text>"):
            self.assertNotIn(helper, asm)

    def test_wide_unique_whole_text_calls_under_scalar_pins(self):
        self.source("""
noinline join(utf16 a,utf16 b) {return a+b}
noinline relay(utf16 a,utf16 b) {return join(a,b)}
noinline inspect(utf16 value) {return value.len()}
noinline work(int n) {
    temp1 int keep=n
    text=relay(utf16("α"),utf16("𐐨"))
    saved=copy(text)
    text+=utf16("!")
    print(text,saved,inspect(text),keep,sep="|")
    return keep
}
print(work(23))
""")
        self.assertEqual(self.command("run").stdout, "α𐐨!|α𐐨|4|23\n23\n".encode())
        asm = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_unique_clone_native_text16>", b"<rt_unique_extend_whole16>",
                       b"<rt_move_unique_whole_text>", b"<rt_drop_unique_whole_text>"):
            self.assertIn(helper, asm)
        for helper in (b"<rt_copy_whole_text>", b"<rt_move_whole_text>", b"<rt_drop_whole_text>"):
            self.assertNotIn(helper, asm)

    def test_whole_text_alias_does_not_cross_unproved_pin_extent(self):
        self.output("""
noinline join(str a,str b) {return a+b}
noinline inspect(str text) {return text.len()}
noinline work(int n) {
    temp0 int first=n
    x=join("a","bc")
    y=x
    print(first,inspect(x))
    release first
    temp0 int second=n+1
    print(inspect(y),second)
    print(y,x)
    release second
    return first+second
}
print(work(7))
""", "7 3\n3 8\nabc abc\n15\n")

    def test_pinned_callees_forward_unique_whole_header(self):
        self.source("""
noinline make(str a,str b,int seed) {
    temp1 int val=seed
    text=a+b
    text+=str(val)
    return text
}
noinline relay(str a,str b,int seed) {
    temp0 int saved=seed+1
    return make(a,b,saved)
}
noinline work(int n) {
    saved3 int marker=n*2
    text=relay("a","b",n)
    print(text,marker)
}
work(23)
""")
        self.assertEqual(self.command("run").stdout,b"ab24 46\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"statically unique result owner"),2)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_move_unique_whole_text>",asm)
        for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
            self.assertNotIn(helper,asm)

    def test_scopes_latches_and_nested_inline(self):
        self.output("""
inline item(int x) {
    temp1 int n = x
    if unlikely n <= 0 { return 0 }
    return n * n
}
total(list(int) xs) {
    temp0 int result = 0
    peel(1) interleave(3) for x in xs {
        arg0 int value = item(x)
        if value == 1 { continue }
        if value > 100 { break }
        result += value
    }
    release result
    temp0 int extra = result + 3
    return result + extra
}
print(total([0,1,2,3,4,5,6,7,8,9,10,11]), total([]))
""", "771 3\n")

    def test_alternate_frame_output_state_and_profiles(self):
        self.source("""
inline fail(int n) {
    apply(alloc = arena) {
        if n < 0 { return err("negative") }
        return n + 4
    }
}
noinline copy_tail(list(int) xs, int n) {
    ebx int index = n
    r12d int lo = index - 1
    r13d int hi = lo + 2
    print(f"range {lo} {hi}")
    return xs[lo:hi]
}
noinline inspect(list(int) xs, int seed) {
    saved0 int a = seed
    saved1 int b = a + 2
    saved2 int c = b + 4
    ebp int d = c + 3
    arg0 int e = 0
    temp1 int f = 0
    ys = copy_tail(xs, b)
    z = ys[:]
    z[e] = c
    z.append(a)
    prefetch(ys)
    print(ys, z)
    match fail(-1) { err(reason) => print(reason, a,b,c,d,e,f) }
    match xs[999] { panic(reason) => print(reason, a,b,c,d,e,f) }
    unroll(3) for x in xs { f += x }
    if cpu.vector.bytes >= 16 { print(dispatch(v3,default){popcount(b)}) }
    return f + a + b + c + d + e
}
print(inspect([0,1,2,3,4,5,6,7,8], 0))
""")
        expected = b"range 1 3\n[1, 2] [6, 2, 0]\nnegative 0 2 6 9 0 0\nOutOfBounds 0 2 6 9 0 0\n1\n53\n"
        binary = self.work / "main"
        for level in (1, 2, 3):
            with self.subTest(level=level):
                listing = self.command("build", "--asm", f"--target=v{level}").stdout
                self.assertIn(b"mov qword [rsp+", listing)
                self.assertEqual(subprocess.check_output([binary], timeout=5), expected)
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if emulator:
            self.command("build", "--asm")
            for model in ("qemu64", "max,-avx2", "max"):
                self.assertEqual(subprocess.check_output([emulator, "-cpu", model, binary], timeout=10), expected)

    def test_alignment_with_all_saved_register_combinations(self):
        program = ["noinline plus(int n) { return n + 9 }"]
        regs = ["ebx", "r12d", "r13d", "r14d", "r15d", "ebp"]
        total = 0
        for mask in range(1 << len(regs)):
            program.append(f"noinline q{mask}(int n) {{")
            for pos, reg in enumerate(regs):
                prefix = reg + " " if mask & (1 << pos) else ""
                program.append(f"{prefix}int p{pos} = n + {pos}")
            program += ["k = plus(p3)", "return p0 + p1 + p2 + p3 + p4 + p5 + k", "}"]
            total += mask * 7 + 27
        program.append("print(" + " + ".join(f"q{i}({i})" for i in range(64)) + ")")
        for full in [False, True]:
            with self.subTest(full=full):
                extra = "\nprint([1])" if full else ""
                result = f"{total}\n" + ("[1]\n" if full else "")
                self.source("\n".join(program) + extra)
                self.command("build", "--asm", "-j4")
                self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), result.encode())

    def test_packed_vector_spills_and_dynamic_views(self):
        source = """
interface Label { str name() }
class Item { str label; name() { return this.label } }
show(int n) {
    ebx int id = n
    r12d int next = id + 1
    r13d int last = next + 1
    a = Item("alpha")
    b = Item("beta")
    list(dyn Label) items = [a, b]
    dyn Label first = items[0]
    dyn Label second = items[1]
"""
        vectors = [f"v{k} = float8({k}, 1, 2, 3, 4, 5, 6, 7)" for k in range(15)]
        source += "\n".join(vectors)
        source += "\nprint(first.name(), second.name(), id, next, last)"
        source += "\nreturn (" + " + ".join(f"v{i}" for i in range(15)) + ").sum()\n}\nprint(show(3))"
        self.source(source)
        for level in (1, 3):
            self.command("build", "--asm", f"--target=v{level}")
            self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"alpha beta 3 4 5\n525.0\n")

    def test_c_abi_nested_calls_and_failure(self):
        self.source("""int panic(IntegerOverflow) bump(int n) {
    saved0 int x = n
    saved1 int y = 1
    saved2 int z = x + y
    return z
}
int panic(IntegerOverflow) twice(int n) {
    ebx int a = n
    r12d int b = bump(a)
    r13d int c = bump(b)
    return c
}
""")
        (self.work / "host.c").write_text("""
#include "pins.h"
int main(void) {
    for (int i = -1024; i <= 1024; ++i) {
        twice_result r = twice(i);
        if (r.tag != TWICE_OK || r.value.ok != i + 2) return 1;
    }
    for (int i = 0; i < 2; ++i) {
        twice_result r = twice(INT32_MAX - i);
        if (r.tag != TWICE_PANIC_INTEGER_OVERFLOW || r.value.integer_overflow.line != 4) return 2;
    }
    return 0;
}
""")
        for mode, suffix in [("shared", "so"), ("archive", "a")]:
            library = f"pins.{suffix}"
            self.command("build", "--asm", "--lib", mode, "main.q", "-o", library)
            subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Werror", "host.c", f"./{library}",
                            "-o", "host"], cwd=self.work, timeout=10, check=True)
            subprocess.run(["./host"], cwd=self.work, timeout=10, check=True)

    def test_proofs_prechecks_and_release(self):
        source = """
int inc(int n) prove requires 0 <= n < 256 { return n + 1 }
process(list(int) xs, int n) {
    arg4 int k = n
    if 0 <= k && k < 100 {
        prove assert 0 <= k < 256
        k = inc(k)
        precheck (k >= 0, k < xs.len()) {
            print(xs[k], k)
        }
        release k
        prove assert k > 0
        return k
    }
    return 0
}
print(process([10,20,30],1))
"""
        self.output(source, "30 2\n2\n")
        self.assertIn(b"indexed load  proved OutOfBounds", self.command("lower").stdout)
        rewritten = self.command("explicit", "--level=bindings").stdout
        self.assertIn(b"release k", rewritten)
        self.output(rewritten, "30 2\n2\n")
        self.fails(source.replace("],1)", "],2)"), "PrecheckFailed")
        self.reject(source.replace("k > 0", "k < 0"), "proof-only clause")

    def test_cache_keys_and_role_changes(self):
        source = """
step(int n) {
    REGISTER int x = n + 2
    print(x)
    release x
    return x - 5
}
print(step(-7))
"""
        for role, reg in [("arg4", "r8d"), ("temp1", "r11d"), ("saved3", "r14d"), ("arg0", "edi")]:
            self.source(source.replace("REGISTER", role))
            self.command("build", "-j4")
            binary = self.work / "main"
            first = binary.read_bytes()
            self.command("build", "-j1")
            self.assertEqual(binary.read_bytes(), first)
            self.assertEqual(subprocess.check_output([binary], timeout=5), b"-5\n-10\n")
            self.command("build", "--no-cache", "-j4")
            self.assertEqual(binary.read_bytes(), first)
            self.assertIn(f"pin {role} to {reg}".encode(), self.command("lower").stdout)

    def test_inline_conflicts_branch_joins_and_cycles(self):
        self.reject("""
inline f(int n) { r8d int x = n; return x }
arg4 int a = 9
print(f(a))
""", "already pinned")
        self.reject("""
f(int n) {
    r8d int x = n
    if n > 0 { release x }
    print(x)
}
f(0)
""", "released consistently")
        self.reject("""
arg5 int x = 7
for i in 0..3 { release x }
print(x)
""", "released consistently")
        self.output("""
noinline f(int n) { r8d int x = n; return x + 1 }
arg4 int a = 9
print(f(a), a)
release a
arg4 int a = a + 2
print(a)
""", "10 9\n11\n")

    def test_invalid_pins(self):
        for code, message in [
            ("r8 int x = 1", "64-bit register"),
            ("r8d int64 x = 1", "32-bit register"),
            ("r9w int8 x = 1", "16-bit register"),
            ("dil bool x = true; arg0 int64 y = 1", "already pinned"),
            ("temp0 int x = 1; r10d int y = 1", "already pinned"),
            ("r8d int x = 2; release x; release x", "no active register binding"),
            ("x = 1; release x", "no register binding"),
            ("release what", "no register binding"),
            ("x = 1; r9d int x = 2", "cannot pin an existing binding"),
            ("r8d int _ = 1", "one named variable"),
            ("r14 double x = 1.0", "integer or bool"),
            ("r15 list(int) xs = [1]", "integer or bool"),
            ("arg0 str text = \"a\"", "integer or bool"),
        ]:
            with self.subTest(code=code):
                self.reject(code, message)
        for unavailable in ["arg6", "arg7", "saved5", "temp2", "ret2", "x0", "w7", "a0", "s4", "t1"]:
            with self.subTest(unavailable=unavailable):
                self.reject(f"{unavailable} int x = 1", "not available on amd64")
        for reserved in ["rax", "rcx", "rdx", "rsi", "rsp", "arg1", "arg2", "arg3", "ret0", "ret1"]:
            with self.subTest(reserved=reserved):
                self.reject(f"{reserved} int64 x = 1", "reserved by the amd64 backend")

    def test_names_are_context_sensitive(self):
        self.output("""
release(int a) { return a + 1 }
r8d = 3
temp0 = 5
x0 = release(r8d + temp0)
print(r8d, temp0, x0)
""", "3 5 9\n")
