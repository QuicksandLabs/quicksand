import os
import random
import shlex
import shutil
import struct
import subprocess

from support import CompilerCase


class ForeignCalls(CompilerCase):
    def library(self, source, mode="shared", check_cache=False):
        self.source(source)
        library = "libapi.so" if mode == "shared" else "libapi.a"
        options = ["--lib", mode, "main.q", "-o", library]
        listing = self.command("build", *options, "--asm").stdout
        header = self.work / "libapi.h"
        declarations = header.read_text()
        if check_cache:
            binary = (self.work / library).read_bytes()
            for flags in (["--no-cache", "-j1"], ["-j4"]):
                self.command("build", *options, *flags)
                self.assertEqual(binary, (self.work / library).read_bytes())
                self.assertEqual(declarations, header.read_text())
        return library, declarations, listing

    def host(self, library, main, definitions="", both=False):
        source = self.work / "host.c"
        source.write_text('#include "libapi.h"\n#include <assert.h>\n#include <limits.h>\n' +
                          definitions + "\nint main(void) {\n" + main + "\nreturn 0;\n}\n")
        compilers = [os.environ.get("CC", "cc")]
        if both and "clang" not in compilers[0] and shutil.which("clang"):
            compilers.append("clang")
        for compiler in compilers:
            with self.subTest(compiler=compiler):
                args = [*shlex.split(compiler), "-std=c17", "-pthread", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-pedantic", "host.c", f"./{library}", "-o", "host"]
                subprocess.run(args, cwd=self.work, timeout=15, check=True)
                subprocess.run(["./host"], cwd=self.work, timeout=10, check=True)

    def test_all_scalar_widths_and_void(self):
        library, header, listing = self.library("""
int8 signed8(int8 x) { return x }
int16 signed16(int16 x) { return x }
int64 signed64(int64 x) { return x }
uint8 unsigned8(uint8 x) { return x }
uint16 unsigned16(uint16 x) { return x }
uint32 unsigned32(uint32 x) { return x }
uint64 unsigned64(uint64 x) { return x }
bool truth(bool x) { return x }
void noop() {}
void panic(AssertionFailed) verify(bool x) { assert x }
""", check_cache=True)
        self.assertIn("void noop(void);", header)
        self.assertNotIn(b"cpuid", listing)
        self.assertNotIn(b"mxcsr", listing)
        self.assertNotIn(b"rt_export_owner", listing)
        self.host(library, """
for (int n = INT8_MIN; n <= INT8_MAX; ++n) {
    assert(signed8(n) == n);
    assert(unsigned8(n) == (uint8_t)n);
}
assert(signed16(INT16_MIN) == INT16_MIN);
assert(signed64(INT64_MIN) == INT64_MIN);
assert(unsigned16(UINT16_MAX) == UINT16_MAX);
assert(unsigned32(UINT32_MAX) == UINT32_MAX);
assert(unsigned64(UINT64_MAX) == UINT64_MAX);
assert(truth(1) && !truth(0));
noop();
assert(verify(1).tag == VERIFY_OK);
assert(verify(0).tag == VERIFY_PANIC_ASSERTION_FAILED);
""", both=True)

    def test_physical_units_are_scalars_at_the_c_boundary(self):
        declarations = """
struct Reading { double(m) length; int(ms) elapsed }
Reading identity(Reading x) { return x }
int8(ms) tiny(int8(ms) n) { return n }
int(ms) echo(int(ms) n) { return n }
double(m) ninth(double(m) a, double(m) b, double(m) c, double(m) d, double(m) e,
                double(m) f, double(m) g, double(m) h, double(m) i) { return i }
float(kg) last(int(s) a, int(s) b, int(s) c, int(s) d, int(s) e, int(s) f, int(s) g,
               float(kg) h, float(kg) i, float(kg) j, float(kg) k, float(kg) l,
               float(kg) m, float(kg) n, float(kg) o, float(kg) p) { return p }
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, header, _ = self.library(declarations, mode, check_cache=True)
                self.assertIn("int32_t echo(int32_t);", header)
                self.assertIn("double length;", header)
                self.assertIn("int32_t elapsed;", header)
                self.assertNotIn("_measure", header)
                self.host(library, """
Reading sample = identity((Reading){2.5, 375});
assert(sample.length == 2.5 && sample.elapsed == 375);
assert(tiny(-117) == -117);
assert(echo(INT_MIN) == INT_MIN);
assert(ninth(1,2,3,4,5,6,7,8,9.125) == 9.125);
assert(last(1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,-16.5f) == -16.5f);
""", both=True)

    def test_source_verifier_recomputes_quantity_argument_spills(self):
        library, _, _ = self.library("""
double(m) ninth(double(m) a, double(m) b, double(m) c, double(m) d, double(m) e,
                double(m) f, double(m) g, double(m) h, double(m) i) { return i }
""")
        file = self.work / library
        image = bytearray(file.read_bytes())
        directory, = struct.unpack_from("<Q", image, 40)
        count, = struct.unpack_from("<H", image, 60)
        sections = [struct.unpack_from("<IIQQQQIIQQ", image, directory + i*64) for i in range(count)]
        symbols, = [section for section in sections if section[1] == 11]
        offset, = struct.unpack_from("<Q", image, symbols[4] + symbols[9] + 8)
        self.assertEqual(image[offset:offset+4], b"\x48\x83\xec\x18")
        for reserve in (8, 40):
            with self.subTest(reserve=reserve):
                image[offset + 3] = reserve
                file.write_bytes(image)
                result = self.command("verify", library, "--file", "main.q", status=1)
                self.assertIn(b"export stack frame differs", result.stderr)

    def test_bounded_recursive_exports_use_native_words(self):
        source = """
int panic(IntegerOverflow | RecursionLimitExceeded) sum(int n) recursion(32) {
    if n == 0 { return 0 }
    return n + sum(n - 1)
}
double panic(IntegerOverflow | RecursionLimitExceeded) scale(double x, int n) recursion(32) {
    if n == 0 { return x }
    return 0.5 + scale(x, n - 1)
}
int panic(IntegerOverflow) dec(int n, int x) {
    if n <= 0 { return x }
    become dec(n-1, x+1)
}
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, _, listing = self.library(source, mode, check_cache=True)
                self.assertIn(b"<rt_export>", listing)
                self.assertIn(b"<rt_word_foreign>", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.host(library, """
sum_result a = sum(20);
assert(a.tag == SUM_OK && a.value.ok == 210);
assert(sum(100).tag == SUM_PANIC_RECURSION_LIMIT_EXCEEDED);
assert(sum(10).value.ok == 55);
scale_result b = scale(1.25, 20);
assert(b.tag == SCALE_OK && b.value.ok == 11.25);
assert(scale(0.0, 100).tag == SCALE_PANIC_RECURSION_LIMIT_EXCEEDED);
assert(scale(-2.5, 10).value.ok == 2.5);
dec_result d = dec(1000000, 3);
assert(d.tag == DEC_OK && d.value.ok == 1000003);
assert(dec(10, INT_MAX).tag == DEC_PANIC_INTEGER_OVERFLOW);
assert(dec(3, 1).value.ok == 4);
""", both=True)

    def test_native_tail_components_reuse_flat_word_exchange(self):
        source = """
bool odd(int n) {
    if n <= 0 { return false }
    become even(n - 1)
}
bool even(int n) {
    if n <= 0 { return true }
    become odd(n - 1)
}
struct Pair { int a; double b }
Pair first(Pair p, int n) {
    if n <= 0 { return p }
    become second(n-1,p.a,p.b)
}
Pair second(int n,int a,double b) {
    if n <= 0 { return Pair(a,b) }
    become first(Pair(a,b+0.5),n-1)
}
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, _, listing = self.library(source, mode, check_cache=True)
                self.assertIn(b"<rt_word_tail_begin>", listing)
                self.assertIn(b"<rt_word_tail_leave>", listing)
                self.assertIn(b"<rt_word_foreign>", listing)
                for legacy in (b"<rt_foreign>", b"<rt_tail_begin>", b"<rt_tail_enter>", b"<rt_tail_leave>"):
                    self.assertNotIn(legacy, listing)
                self.host(library, """
assert(odd(789123) && even(456780));
assert(!odd(200000) && !even(17));
Pair r = first((Pair){-123,1.0},100001);
assert(r.a == -123 && r.b == 25001.0);
r = second(100001,-12,-2.0);
assert(r.a == -12 && r.b == 24998.5);
""", both=True)

    def test_mixed_tail_component_keeps_a_consistent_convention(self):
        library, _, listing = self.library("""
private int relay(str text, int n) { return n if text == "x" else 0 }
int run(int n) { become relay("x", n) }
""", check_cache=True)
        self.assertIn(b"<rt_tail_begin>", listing)
        self.assertNotIn(b"<rt_word_tail_begin>", listing)
        self.host(library, "assert(run(-12) == -12 && run(42) == 42);")

    def test_expanded_record_export_retains_native_packet_layout(self):
        library, _, listing = self.library("""
struct Pair { int a; double b }
Pair accumulate(int n, double v) {
    unroll(3) for i in 1..n { v += 0.5 }
    return Pair(n,v)
}
""", check_cache=True)
        self.assertIn(b"<rt_word_foreign>", listing)
        self.assertNotIn(b"<rt_foreign>", listing)
        self.host(library, """
Pair a = accumulate(100,1.25);
assert(a.a == 100 && a.b == 51.25);
a = accumulate(7,0.5);
assert(a.a == 7 && a.b == 4.0);
""", both=True)

    def test_source_verifier_recomputes_native_record_packet(self):
        library, _, listing = self.library("""
struct Pair { int64 x; double y }
Pair echo(Pair p) { return p }
""")
        self.assertIn(b"<rt_word_foreign>", listing)
        self.assertNotIn(b"<rt_foreign>", listing)
        file = self.work / library
        image = bytearray(file.read_bytes())
        directory, = struct.unpack_from("<Q", image, 40)
        count, = struct.unpack_from("<H", image, 60)
        sections = [struct.unpack_from("<IIQQQQIIQQ", image, directory + i*64) for i in range(count)]
        symbols, = [section for section in sections if section[1] == 11]
        offset, = struct.unpack_from("<Q", image, symbols[4] + symbols[9] + 8)
        # 136-byte external ABI frame plus four native 8-byte words.
        self.assertEqual(image[offset:offset+7], b"\x48\x81\xec\xa8\x00\x00\x00")
        for reserve in (152, 264):
            with self.subTest(reserve=reserve):
                struct.pack_into("<I", image, offset+3, reserve)
                file.write_bytes(image)
                result = self.command("verify", library, "--file", "main.q", status=1)
                self.assertIn(b"export stack frame differs", result.stderr)

    def test_small_records_nested_layout_and_return_register_classes(self):
        declarations = """
struct DD { double x; double y }
struct Mixed { int a; float b; double c }
struct Other { double x; int64 y }
struct Tiny { uint8 x; int16 y }
struct Nested { Tiny p; float q; Tiny r }
struct Floats { float x; float y; float z }
DD rotate(DD x) { return DD(x.y, x.x) }
Mixed mixed_value(Mixed a, float v) { return Mixed(a.a, a.b + v, a.c) }
Other other_value(Other b) { return b }
Nested nest(Nested c) { return Nested(c.r, c.q, c.p) }
Floats reverse3(Floats f) { return Floats(f.z, f.y, f.x) }
(int first, double second) pieces(int a, double b) { return a,b }
(int, float) unnamed(int a, float b) { return a,b }
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, header, listing = self.library(declarations, mode, check_cache=True)
                self.assertIn("} pieces_value;", header)
                self.assertIn(b"<rt_word_foreign>", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.assertIn(b"stmxcsr", listing)
                self.assertIn(b"ldmxcsr", listing)
                self.host(library, """
_Static_assert(sizeof(Nested) == 12 && sizeof(DD) == 16, "native record sizes");
DD d = rotate((DD){1.5, -0.5});
assert(d.x == -0.5 && d.y == 1.5);
Mixed m = mixed_value((Mixed){-12, -0.25f, 3.5}, 2.0f);
assert(m.a == -12 && m.b == 1.75f && m.c == 3.5);
Other o = other_value((Other){1.5, INT64_MIN + 1});
assert(o.x == 1.5 && o.y == INT64_MIN + 1);
Nested n = nest((Nested){{1,-7}, -1.5f, {255,32767}});
assert(n.p.x == 255 && n.p.y == 32767 && n.q == -1.5f && n.r.x == 1 && n.r.y == -7);
Floats f = reverse3((Floats){-0.5f, 1.25f, 3.5f});
assert(f.x == 3.5f && f.y == 1.25f && f.z == -0.5f);
pieces_value p = pieces(-12345, 9.25);
assert(p.first == -12345 && p.second == 9.25);
unnamed_value u = unnamed(7, -2.5f);
assert(u.out0 == 7 && u.out1 == -2.5f);
""", both=True)

    def test_typed_outcomes_declared_order_and_native_c_layout(self):
        source = """
struct BadOffset { int offset }
struct RetryLater { int delay }
struct EmptyError {}
struct BigError { int64 offset; double value; int flag }
struct RealError { double value }
struct FloatError { float value }
int? err(BadOffset | RetryLater) produce(int n) {
    if n<0 {return err(BadOffset(n))}
    if n==0 {return err(RetryLater(12))}
    if n==2 {return none}
    return n
}
int? err(RetryLater | BadOffset) relay(int n) { return produce(n) }
int err(BigError | EmptyError) big(int n,double v) {
    if n<0 {return err(BigError((int64)n,v,17))}
    if n==0 {return err(EmptyError())}
    return n
}
double err(RealError) real_result(double x,bool fail) {
    if fail { return err(RealError(x)) }
    return x
}
float err(FloatError) float_result(float x,bool fail) {
    if fail { return err(FloatError(x)) }
    return x
}
int panic(BadOffset | IntegerOverflow) checked(int n,bool fail) {
    if fail {return panic(BadOffset(n))}
    return n+1
}
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, header, listing = self.library(source, mode, check_cache=True)
                self.assertIn("BadOffset bad_offset;", header)
                self.assertIn("RetryLater retry_later;", header)
                self.assertIn("BIG_ERR_EMPTY_ERROR 0x8001", header)
                self.assertIn(b"<rt_typed_foreign>", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.host(library, """
_Static_assert(sizeof(produce_result)==8, "small combined outcome");
_Static_assert(offsetof(produce_result,value)==4, "small payload");
_Static_assert(sizeof(big_result)==32, "large combined outcome");
_Static_assert(offsetof(big_result,value)==8, "large payload");
_Static_assert(sizeof(real_result_result)==16, "SSE payload");
_Static_assert(sizeof(float_result_result)==8, "float payload");
assert(PRODUCE_ERR_BAD_OFFSET==0x8000 && RELAY_ERR_BAD_OFFSET==0x8001);
assert(PRODUCE_ERR_RETRY_LATER==0x8001 && RELAY_ERR_RETRY_LATER==0x8000);
produce_result a=produce(-44);
assert(a.tag==PRODUCE_ERR_BAD_OFFSET && a.value.bad_offset.offset==-44);
relay_result b=relay(-55);
assert(b.tag==RELAY_ERR_BAD_OFFSET && b.value.bad_offset.offset==-55);
b=relay(0);
assert(b.tag==RELAY_ERR_RETRY_LATER && b.value.retry_later.delay==12);
b=relay(2); assert(b.tag==RELAY_NONE);
b=relay(9); assert(b.tag==RELAY_OK && b.value.ok==9);
big_result c=big(-9,2.5);
assert(c.tag==BIG_ERR_BIG_ERROR && c.value.big_error.offset==-9 && c.value.big_error.value==2.5 && c.value.big_error.flag==17);
c=big(0,4.0); assert(c.tag==BIG_ERR_EMPTY_ERROR);
c=big(7,1.0); assert(c.tag==BIG_OK && c.value.ok==7);
real_result_result r=real_result(-2.25,1);
assert(r.tag==REAL_RESULT_ERR_REAL_ERROR && r.value.real_error.value==-2.25);
r=real_result(3.5,0); assert(r.tag==REAL_RESULT_OK && r.value.ok==3.5);
float_result_result f=float_result(-1.75f,1);
assert(f.tag==FLOAT_RESULT_ERR_FLOAT_ERROR && f.value.float_error.value==-1.75f);
f=float_result(0.125f,0); assert(f.tag==FLOAT_RESULT_OK && f.value.ok==0.125f);
checked_result p=checked(-24,1);
assert(p.tag==CHECKED_PANIC_BAD_OFFSET && p.value.bad_offset.offset==-24);
p=checked(INT_MAX,0);
assert(p.tag==CHECKED_PANIC_INTEGER_OVERFLOW && p.value.integer_overflow.line>0);
p=checked(9,0); assert(p.tag==CHECKED_OK && p.value.ok==10);
""", definitions="#include <stddef.h>", both=True)

    def test_split_tuples_large_records_and_failure_buffer(self):
        declarations = """struct Point { int x; double y }
struct Cube { Point pt; float v }
Point? pick(Point p, bool skip) { if skip { return none } return p }
Point panic(IntegerOverflow) offset(Point p, int n) { return Point(p.x + n, p.y) }
(int64 a, int64 b, int c) err(BadValue) coords(int64 x, int n) { return x,x,n }
Cube err(BadValue) expand(Cube c, float u) { return Cube(c.pt, c.v+u) }
Cube? err(InvalidInteger | BadValue) panic(IntegerOverflow) create(int n) {
    if n == 0 { return none }
    if n < 0 { n = int.parse("bad") }
    return Cube(Point(n + 3, 2.5), 1.0)
}
"""
        for mode in ("archive", "shared"):
            with self.subTest(mode=mode):
                library, header, listing = self.library(declarations, mode, check_cache=True)
                self.assertIn(b"<rt_word_foreign>", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.assertIn("uint16_t coords(int64_t *restrict a, int64_t *restrict b, int32_t *restrict c,", header)
                self.assertIn("uint16_t expand(Cube *out, expand_failure *restrict failure, const Cube *, float);", header)
                self.assertIn("uint16_t create(Cube *restrict out,", header)
                self.host(library, """
Point x = {2, 3.5};
pick_result p = pick(x,0);
assert(p.tag == PICK_OK && p.value.ok.x == 2 && p.value.ok.y == x.y);
assert(pick(x,1).tag == PICK_NONE);
offset_result o = offset(x, 3);
assert(o.tag == OFFSET_OK && o.value.ok.x == 5 && o.value.ok.y == x.y);
assert(offset(x, INT_MAX).tag == OFFSET_PANIC_INTEGER_OVERFLOW);
int64_t a = -1, b = 0;
int n = 0;
coords_failure err;
assert(coords(&a,&b,&n,&err,-12,4) == COORDS_OK && a == b && b == -12 && n == 4);
assert(coords(0,&a,&n,&err,3,5) == COORDS_ERR_BAD_VALUE && err.bad_value.line == 5 && a == -12);
Cube c = {x, 1.75f};
expand_failure fail;
assert(expand(&c,&fail,&c,0.25f) == EXPAND_OK && c.pt.y == 3.5 && c.v == 2.0f);
assert(expand(0,&fail,&c,0.25f) == EXPAND_ERR_BAD_VALUE);
assert(expand(&c,&fail,0,0.25f) == EXPAND_ERR_BAD_VALUE);
assert(expand(&c,0,&c,0.25f) == EXPAND_ERR_BAD_VALUE);
_Static_assert(CREATE_ERR_INVALID_INTEGER == 0x8000 && CREATE_ERR_BAD_VALUE == 0x8001, "error order");
create_failure f;
f.invalid_integer.line = 999;
assert(create(&c,&f,0) == CREATE_NONE && c.pt.x == 2 && f.invalid_integer.line == 999);
assert(create(&c,&f,-1) == CREATE_ERR_INVALID_INTEGER && f.invalid_integer.line == 9 && c.pt.x == 2);
assert(create(&c,&f,INT_MAX) == CREATE_PANIC_INTEGER_OVERFLOW && f.integer_overflow.line == 10);
assert(create(&c,&f,8) == CREATE_OK && c.pt.x == 11 && c.pt.y == 2.5 && c.v == 1.0f);
""", both=True)

    def test_random_mixed_register_and_stack_calls(self):
        kinds = ("float", "double", "int", "int64", "uint64", "int8", "uint16")
        rng = random.Random(4971)
        functions, calls = [], []
        for n in (1, 6, 7, 8, 9, 14, 15, 16, 31, 32, 63, 64):
            parameters, values = [], []
            for j in range(n):
                t = rng.choice(kinds)
                parameters.append(f"{t} x{j}")
                value = rng.randint(1, 100)
                if not t.startswith("u") and rng.randrange(2):
                    value *= -1
                values.append(value + 0.25 if t in ("float", "double") else value)
            expr = " + ".join(f"(double)x{j} * {j + 1}.0" for j in range(n))
            functions.append(f"double check{n}({', '.join(parameters)}) {{ return {expr} }}")
            expected = sum((j + 1) * v for j, v in enumerate(values))
            calls.append(f"assert(check{n}({', '.join(map(str, values))}) == {expected});")
        library, _, listing = self.library("\n".join(functions))
        self.assertNotIn(b"rt_foreign", listing)
        self.host(library, "\n".join(calls), both=True)

    def test_stack_aggregate_rolls_back_both_register_pools(self):
        library, _, _ = self.library("""
struct Two { int64 a; int64 b }
struct RealPair { double a; double b }
struct Mixed { double a; int64 b }
Two many(int a, int b, int c, int d, int e, Two x, int y) { return Two(x.b,(int64)y) }
RealPair real(double a,double b,double c,double d,double e,double f,double g, RealPair x, double y) {
    return RealPair(x.a,y)
}
Mixed fewer(int a,int b,int c,int d,int e,int f, Mixed x, double y) { return Mixed(y,x.b) }
Mixed inverse(double a,double b,double c,double d,double e,double f,double g,double h, Mixed x,int64 y) {
    return Mixed(x.a,y)
}
""")
        self.host(library, """
Two a = many(1,2,3,4,5,(Two){100,200},-500);
assert(a.a == 200 && a.b == -500);
RealPair b = real(1,2,3,4,5,6,7,(RealPair){8.5,9.25},-3.5);
assert(b.a == 8.5 && b.b == -3.5);
Mixed c = fewer(1,2,3,4,5,6,(Mixed){-1.5,15},7.25);
assert(c.a == 7.25 && c.b == 15);
Mixed d = inverse(1,2,3,4,5,6,7,8,(Mixed){-1.5,15},INT64_MIN);
assert(d.a == -1.5 && d.b == INT64_MIN);
""", both=True)

    def test_host_rounding_and_denormals_restored_on_all_returns(self):
        library, _, listing = self.library("""
double plus(double a, double b) { return a + b }
double convert(float x) { return (double)x }
int _decide(float x) { return 1 if x > 16777216.0 else 0 }
int through(int x) { return _decide((float)x) }
double? option(double x, bool absent) { if absent { return none } return x }
double panic(AssertionFailed) required(double x) { assert x >= 0.0; return x }
""")
        self.assertEqual(listing.count(b"stmxcsr"), 5)
        self.host(library, """
unsigned saved = _mm_getcsr();
unsigned altered = 0xdfc0u;
_mm_setcsr(altered);
assert(plus(1, 0x1p-53) == 1);
assert(_mm_getcsr() == altered);
double real = convert(0x1p-149f);
assert(_mm_getcsr() == altered);
assert(through(16777217) == 0 && _mm_getcsr() == altered);
option_result empty = option(4.25,1);
assert(empty.tag == OPTION_NONE && _mm_getcsr() == altered);
option_result full = option(4.25,0);
assert(full.tag == OPTION_OK && full.value.ok == 4.25 && _mm_getcsr() == altered);
required_result bad = required(-1);
assert(bad.tag == REQUIRED_PANIC_ASSERTION_FAILED && _mm_getcsr() == altered);
required_result good = required(8.5);
assert(good.tag == REQUIRED_OK && good.value.ok == 8.5 && _mm_getcsr() == altered);
_mm_setcsr(saved);
assert(real == 0x1p-149);
""", "#include <xmmintrin.h>", both=True)

    def test_hidden_output_pointer_checks_and_sparse_failure_tags(self):
        library, _, _ = self.library("""struct Wide { int64 a; int64 b; bool enabled }
int64 err(InvalidInteger | BadValue) keep(Wide x) { return x.a if x.enabled else x.b }
Wide err(BadValue) echo(Wide x) { return x }
(int64, int64, int64) err(BadValue) triple(int64 x) { return x,x,x }
""")
        self.host(library, """
Wide x = {11,22,1};
assert(keep(&x).value.ok == 11);
assert(keep(0).tag == KEEP_ERR_BAD_VALUE);
assert(keep((const Wide *)(uintptr_t)(UINTPTR_MAX - 7)).tag == KEEP_ERR_BAD_VALUE);
_Alignas(8) unsigned char space[sizeof(Wide) + 8];
assert(keep((const Wide *)(const void *)(space + 1)).tag == KEEP_ERR_BAD_VALUE);
unsigned char *bytes = (unsigned char *)(void *)&x;
bytes[offsetof(Wide,enabled)] = 2;
keep_result invalid = keep(&x);
assert(invalid.tag == 0x8001 && invalid.value.bad_value.line == 2);
bytes[offsetof(Wide,enabled)] = 0;
assert(keep(&x).value.ok == 22);
echo_failure err;
assert(echo(&x,&err,&x) == ECHO_OK && x.a == 11 && x.b == 22 && !x.enabled);
triple_failure failure;
int64_t a = 7, b = 8, c = 9;
int64_t * volatile target = &b;
assert(triple(&a, target, &b, &failure, 10) == TRIPLE_ERR_BAD_VALUE);
assert(a == 7 && b == 8 && c == 9 && failure.bad_value.line == 4);
assert(triple(&a, &b, &c, &failure, 10) == TRIPLE_OK && a == 10 && b == 10 && c == 10);
""", "#include <stddef.h>")

    def test_extern_fp_respects_host_rounding_and_denormal_modes(self):
        source = """
struct Pair { double a; double b }
double plus(double a, double b) { return a + b }
extern_fp(host) double host_plus(double a, double b) { return a + b }
double host_convert(float x) extern_fp(host) { return (double)x }
double panic(AssertionFailed) host_checked(double a, double b) extern_fp(host) {
    assert a >= 0.0
    return a + b
}
extern_fp(host) double host_pair(Pair p) { return p.a + p.b }
double outer(Pair p) { return host_pair(p) }
"""
        library, _, listing = self.library(source, check_cache=True)
        self.assertEqual(listing.count(b"stmxcsr"), 2)
        self.host(library, """
unsigned saved = _mm_getcsr();
unsigned altered = 0xdfc0u;
_mm_setcsr(altered);
assert(plus(1,0x1p-53) == 1 && _mm_getcsr() == altered);
assert(host_plus(1,0x1p-53) == 0x1.0000000000001p0);
assert((_mm_getcsr() & ~0x3fu) == altered);
assert(host_convert(0x1p-149f) == 0.0);
host_checked_result good = host_checked(1,0x1p-53);
assert(good.tag == HOST_CHECKED_OK && good.value.ok == 0x1.0000000000001p0);
assert(host_checked(-1,0).tag == HOST_CHECKED_PANIC_ASSERTION_FAILED);
assert(host_pair((Pair){1,0x1p-53}) == 0x1.0000000000001p0);
unsigned sticky = _mm_getcsr();
assert(outer((Pair){1,0x1p-53}) == 1 && _mm_getcsr() == sticky);
_mm_setcsr(saved);
""", "#include <xmmintrin.h>", both=True)

    def test_small_optional_values_return_in_system_v_registers(self):
        types = [
            ("int8", "INT8_MIN", 2), ("uint8", "UINT8_MAX", 2), ("bool", "1", 2),
            ("int16", "INT16_MIN", 4), ("uint16", "UINT16_MAX", 4),
            ("int", "INT32_MIN", 8), ("uint32", "UINT32_MAX", 8),
            ("int64", "INT64_MIN", 16), ("uint64", "UINT64_MAX", 16),
            ("float", "-0x1.fffffep100f", 8), ("double", "-0x1.fffffffffffffp1000", 16),
        ]
        source, calls = [], []
        for kind, value, size in types:
            name = "optional_" + kind
            source.append(f"{kind}? {name}({kind} x, bool absent) {{ if absent {{ return none }} return x }}")
            calls.append(f"""
_Static_assert(sizeof({name}_result) == {size}, "optional size");
{name}_result a_{kind} = {name}({value},0);
assert(a_{kind}.tag == {name.upper()}_OK && a_{kind}.value.ok == {value});
assert({name}({value},1).tag == {name.upper()}_NONE);
""")
        for mode in ("archive", "shared"):
            with self.subTest(mode=mode):
                library, _, listing = self.library("\n".join(source), mode, check_cache=True)
                self.assertNotIn(b"rt_foreign", listing)
                self.assertNotIn(b"rt_terminate", listing)
                self.host(library, "\n".join(calls), both=True)

    def test_small_failure_values_return_in_system_v_registers(self):
        source = """int64? panic(AssertionFailed | IntegerOverflow) sum(int64 x, int64 y) {
    if x == 0 { return none }
    assert y >= 0
    return x+y
}
int8 panic(IntegerOverflow) plus_one(int8 x) { return x + 1 }
float panic(AssertionFailed) single(float x) { assert x > 0.0; return x }
double? panic(AssertionFailed) maybe(double x) { if x == 0.0 { return none } assert x > 0.0; return x }
void panic(AssertionFailed) validate(bool ok) { assert ok }
"""
        reverse = source.replace("AssertionFailed | IntegerOverflow", "IntegerOverflow | AssertionFailed")
        for variant in (source, reverse, source):
            with self.subTest(variant=variant):
                library, _, listing = self.library(variant, check_cache=True)
                self.assertNotIn(b"rt_foreign", listing)
                self.assertNotIn(b"rt_terminate", listing)
                self.host(library, """
sum_result good = sum(INT64_MIN,4);
assert(good.tag == SUM_OK && good.value.ok == INT64_MIN + 4);
assert(sum(0,-1).tag == SUM_NONE);
sum_result assertion = sum(1,-1), overflow = sum(INT64_MAX,1);
assert(assertion.tag == SUM_PANIC_ASSERTION_FAILED && assertion.value.assertion_failed.line == 3);
assert(overflow.tag == SUM_PANIC_INTEGER_OVERFLOW && overflow.value.integer_overflow.line == 4);
plus_one_result small = plus_one(-100), error = plus_one(INT8_MAX);
assert(small.tag == PLUS_ONE_OK && small.value.ok == -99);
assert(error.tag == PLUS_ONE_PANIC_INTEGER_OVERFLOW && error.value.integer_overflow.line == 6);
single_result f = single(1.25f);
assert(f.tag == SINGLE_OK && f.value.ok == 1.25f);
assert(single(-1).value.assertion_failed.line == 7);
maybe_result d = maybe(3.125);
assert(d.tag == MAYBE_OK && d.value.ok == 3.125);
assert(maybe(-2).value.assertion_failed.line == 8 && maybe(0).tag == MAYBE_NONE);
assert(validate(1).tag == VALIDATE_OK && validate(0).value.assertion_failed.line == 9);
""", both=True)

    def test_native_cpu_dispatch_inside_a_c_export(self):
        source = """
struct Pair { int a; double b }
Pair target_pair(Pair p) target(v3, default) {
    if cpu.here.page.size == 4096 { return Pair(p.a,p.b+0.5) }
    return p
}
Pair relay(Pair p) { return target_pair(p) }
int panic(IntegerOverflow) inc(int x) target(v3, default) { return x+1 }
int panic(IntegerOverflow) forward(int x) { return inc(x) }
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, _, listing = self.library(source, mode, check_cache=True)
                self.assertIn(b"<rt_processor_word_foreign>", listing)
                self.assertNotIn(b"<rt_processor_foreign>", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.host(library, """
Pair p = {-123,1.25};
Pair a = target_pair(p), b = relay(p);
assert(a.a == -123 && b.a == a.a && b.b == a.b);
assert(a.b == (sysconf(_SC_PAGESIZE) == 4096 ? 1.75 : 1.25));
assert(forward(7).tag == FORWARD_OK && forward(7).value.ok == 8);
assert(forward(INT_MAX).tag == FORWARD_PANIC_INTEGER_OVERFLOW);
assert(forward(11).value.ok == 12);
""", definitions="#include <unistd.h>", both=True)

    def test_mixed_single_thread_and_cpu_entry(self):
        source = """struct Pair { int64 a; double b }
single_thread Pair retained(Pair p) target(v3, default) { return p }
single_thread double scaled(double a) { return a + 1.5 }
double portable(double a) target(v2, default) { return a if cpu.here.page.size == 4096 else 0.0 }
"""
        for mode in ("shared", "archive"):
            with self.subTest(mode=mode):
                library, _, listing = self.library(source, mode, check_cache=True)
                self.assertIn(b"cpuid", listing)
                self.assertIn(b"rt_export_owner", listing)
                self.assertIn(b"word_foreign", listing)
                self.assertNotIn(b"<rt_foreign>", listing)
                self.host(library, """
retained_result first = retained((Pair){2, -3.25});
assert(first.tag == RETAINED_OK && first.value.ok.a == 2 && first.value.ok.b == -3.25);
pthread_t thread;
assert(!pthread_create(&thread,0,other,0));
assert(!pthread_join(thread,0));
scaled_result ok = scaled(3.75);
assert(ok.tag == SCALED_OK && ok.value.ok == 5.25);
""", """
#include <pthread.h>
static void *other(void *arg) {
    retained_result denied = retained((Pair){3, -1.25});
    assert(denied.tag == RETAINED_PANIC_WRONG_THREAD && denied.value.wrong_thread.line == 2);
    scaled_result wrong = scaled(2.5);
    assert(wrong.tag == SCALED_PANIC_WRONG_THREAD && wrong.value.wrong_thread.line == 3);
    assert(portable(5.5) == 5.5);
    return arg;
}
""")

    def test_ffi_rejections_precede_artifact_generation(self):
        large = "struct Large { double x; double y; double z }\n"
        for declaration, issue in [
            (large + "double pick(Large v) { return v.x }", "err(BadValue)"),
            (large + "Large make() { return Large(0.0,1.0,2.0) }", "err(BadValue)"),
            ("int err panic(IntegerOverflow) f(int x) { return x+x }", "must name each error"),
            ("int err(BadValue) panic f(int x) { return x+x }", "must name each panic"),
            ("int err(str) f(int x) { return x }", "string failures"),
            ("struct Data { str value }\nint unused() { return 1 }", "unsupported C boundary"),
            ("struct Data { bool flag }\nbool pick(Data d) { return d.flag }", "err(BadValue)"),
            ("struct Data { int case }\nint unused() { return 1 }", "reserved C name"),
            ("struct useful_result { int n }\nint? useful() { return 1 }", "collision"),
            ("int api(int x) { return x }\nint API_H() { return 0 }", "collision"),
            ("int32_t() { return 1 }", "explicit signature"),
            ("int uint64_t() { return 1 }", "reserved C name"),
            ("int INT32_MAX() { return 1 }", "reserved C name"),
            ("int measure(list(int) x) { return x.len() }", "unsupported C boundary"),
            ("extern_fp(host) int f() extern_fp(host) { return 1 }", "duplicate extern_fp"),
            ("extern_fp(fast) int f() { return 1 }", "expected 'host'"),
        ]:
            with self.subTest(declaration=declaration):
                self.source(declaration)
                result = self.command("build", "--lib", "shared", "main.q", "-o", "libapi.so", status=1)
                self.assertIn(issue, result.stderr.decode())
                self.assertFalse((self.work / "libapi.so").exists())
                self.assertFalse((self.work / "libapi.h").exists())

    def test_scalar_call_components_restore_the_correct_convention(self):
        source = """double scale(double x, float y) { return x * (double)y }
double relay(double x) { return scale(x, 1.25) }
int64 extend(int n) { return (int64)n }
int64 edge(int a,int b,int c,int d,int e,int f,int8 g,int16 h,int i,int64 j) {
    return extend(h) if a < b else j
}
"""
        guard = "double panic(AssertionFailed) guarded(double x) { assert x >= 0.0; return relay(x) }\n"
        for extra in ("", guard, ""):
            with self.subTest(extra=extra):
                library, _, listing = self.library(source + extra, check_cache=True)
                self.assertEqual(b"rt_word_foreign" in listing, bool(extra))
                self.assertNotIn(b"rt_foreign", listing)
                self.assertNotIn(b"rt_export:", listing)
                calls = """
assert(scale(2.5, 4.0f) == 10.0);
assert(relay(-2.0) == -2.5);
assert(extend(INT32_MIN) == INT32_MIN);
assert(edge(1,2,3,4,5,6,-7,-29999,-9,INT64_MAX) == -29999);
assert(edge(2,1,3,4,5,6,-7,-29999,-9,INT64_MAX) == INT64_MAX);
"""
                if extra:
                    calls += """
assert(guarded(-1).tag == GUARDED_PANIC_ASSERTION_FAILED);
guarded_result good = guarded(3.0);
assert(good.tag == GUARDED_OK && good.value.ok == 3.75);
"""
                self.host(library, calls)

    def test_flat_classes_tuple_argument_aliases_and_many_hidden_outputs(self):
        library, header, _ = self.library("""
class Item { uint64 number; double weight }
Item around(Item x) { return x }
(int low, int high) bounds(int a, int b) { return a,b }
(int low, int high) swap_bounds((int low, int high) p) { return p.high, p.low }
(int failure1, int failure, int a, int b, int c, double d, int64 e, float f) err(BadValue) many(int x, float y, int64 z) {
    return x, x, x, x, x, (double)y, z, y
}
""")
        self.assertIn("many_failure *restrict failure2", header)
        self.host(library, """
Item t = around((Item){UINT64_MAX, -1.25});
assert(t.number == UINT64_MAX && t.weight == -1.25);
bounds_value b = bounds(-11, 44);
swap_bounds_value r = swap_bounds(b);
assert(r.low == 44 && r.high == -11);
int n[5] = {0};
double d = 0;
int64_t e = 0;
float f = 0;
many_failure error;
assert(many(n,n+1,n+2,n+3,n+4,&d,&e,&f,&error,-7,1.25f,INT64_MIN) == MANY_OK);
for (unsigned j = 0; j < 5; ++j) assert(n[j] == -7);
assert(d == 1.25 && e == INT64_MIN && f == 1.25f);
assert(many(n,n+1,n+2,n+3,n+4,&d,&e,0,&error,1,3.0f,42) == MANY_ERR_BAD_VALUE);
assert(n[0] == -7 && e == INT64_MIN);
""", both=True)

    def test_aggregate_threshold_and_visibility_changes_after_an_edit(self):
        small = "struct Size { uint64 a; double b }\nSize pass_size(Size x) { return x }"
        large = "struct Size { uint64 a; double b; int c }\nSize err(BadValue) pass_size(Size x) { return x }"
        for source in (small, large, small):
            library, header, _ = self.library(source, check_cache=True)
            if source == small:
                self.assertIn("Size pass_size(Size);", header)
                self.host(library, "Size s = pass_size((Size){42, 1.5}); assert(s.a == 42 && s.b == 1.5);")
            else:
                self.assertIn("uint16_t pass_size(Size *out, pass_size_failure *restrict failure, const Size *);",
                              header)
                self.host(library, """
Size s = {12, 3.25, -77};
pass_size_failure error;
assert(pass_size(&s, &error, &s) == PASS_SIZE_OK && s.a == 12 && s.b == 3.25 && s.c == -77);
""")
