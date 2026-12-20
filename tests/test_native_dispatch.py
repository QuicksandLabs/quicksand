import json
import os
import shutil
import subprocess

from support import CompilerCase


class CpuDispatch(CompilerCase):
    profiles = """
bits(int n) { return popcount(n) }
scaled(int n) { return target.vector.bytes + (uint64) bits(n) }
leaf(int n) target(v4, v3, v2, default) { return scaled(n) }
print(dispatch(v4, v3, v2, default) { scaled(1) }, leaf(3))
print(dispatch(v4, v3, default, prefer(256)) { leaf(7) })
"""

    def emulate(self, model, expected, status=0, binary="main"):
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")
        proc = subprocess.run([emulator, "-cpu", model, self.work / binary], capture_output=True,
                              cwd=self.work, timeout=10)
        self.assertEqual(proc.returncode, status, proc.stderr)
        self.assertEqual(proc.stdout, expected.encode())
        if status:
            self.assertIn(b"UnsupportedCpu", proc.stderr)
        else:
            self.assertNotIn(b"storage imbalance", proc.stderr)

    def test_fixed_targets_elide_runtime_dispatch(self):
        self.source(self.profiles)
        for level, width in [(1, 16), (2, 16), (3, 32), (4, 64)]:
            with self.subTest(level=level):
                arg = f"--target=x86-64-v{level}"
                out = self.command("lower", arg).stdout
                self.assertIn(f"vector width {width} bytes".encode(), out)
                self.assertNotIn(b"CPU dispatch test", out)
                self.assertNotIn(b"via startup table", out)
                self.assertIn(b"scalar bit count" if level == 1 else b"popcnt", out)
                expected = f"{width + 1} {width + 2}\n{min(width, 32) + 3}\n"
                result = self.command("run", arg)
                self.assertEqual(result.stdout.decode(), expected)

    def test_dispatch_falls_back_on_each_missing_v3_feature(self):
        self.source(self.profiles)
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertFalse(b"UnsupportedCpu" in image)
        self.assertFalse(b"/sys/devices" in image)
        self.emulate("max,-avx512f", "33 34\n35\n")
        for model in ("qemu64", "Nehalem"):
            self.emulate(model, "17 18\n19\n")
        for feature in ("popcnt", "abm", "bmi1", "bmi2", "xsave", "avx", "avx2", "fma", "f16c",
                        "movbe", "lahf-lm", "sse4.1", "sse4.2", "ssse3", "cx16"):
            with self.subTest(missing=feature):
                self.emulate(f"max,-{feature}", "17 18\n19\n")

    def test_dynamic_and_static_guards_are_independent(self):
        self.source("""
required(int n) { return popcount(n) }
optional(int n) target(v3, default) { return lzcnt(n) + tzcnt(n) }
print(required(12), optional(12))
""")
        self.command("build")
        self.emulate("Nehalem", "2 30\n")
        self.emulate("max,-abm,-bmi1", "2 30\n")
        self.emulate("max,-popcnt", "", status=1)

    def test_partial_features_and_logical_lanes(self):
        self.source("""
evaluate(float8 a) {
    b = fma(a, a, -a)
    m = b > 3.0
    n = m & !(!m)
    print(target.vector.bytes, b.sum(), m.sum(), n.sum(), select(n, -b, b).sum())
}
""" + "\n".join(f"dispatch({name}, default) {{ evaluate(float8(1,2,3,4,5,6,7,8)) }}"
               for name in ("v3", "avx", "avx2", "fma")))
        self.command("build")
        for model, widths in [
            ("qemu64", (16, 16, 16, 16)),
            ("max,-avx", (16, 16, 16, 16)),
            ("max,-xsave", (16, 16, 16, 16)),
            ("max,-avx2", (16, 32, 16, 32)),
            ("max,-popcnt", (16, 32, 32, 32)),
            ("max,-fma", (16, 32, 32, 16)),
            ("max", (32, 32, 32, 32)),
        ]:
            with self.subTest(model=model):
                self.emulate(model, "".join(f"{width} 168.0 6 6 -164.0\n" for width in widths))

    def test_single_feature_profiles(self):
        self.source("""
counts(int x) {
    a = dispatch(popcnt, default) { popcount(x) }
    b = dispatch(lzcnt, default) { lzcnt(x) }
    c = dispatch(bmi1, default) { tzcnt(x) }
    print(a, b, c)
}
counts(0)
counts(160)
print(dispatch(avx512vbmi2, default) { target.vector.bytes })
""")
        ir = self.command("lower").stdout
        for required in (b"scalar bit count", b"popcnt", b"lzcnt", b"tzcnt", b"bsr", b"bsf"):
            self.assertIn(required, ir)
        self.command("build")
        for model in ["qemu64", "max,-abm", "max,-popcnt", "max,-bmi1", "max,-xsave"]:
            with self.subTest(model=model):
                self.emulate(model, "0 32 32\n2 24 5\n16\n")

    def test_nested_contexts_clamp_both_dispatch_forms(self):
        self.source("""
width() { return target.vector.bytes }
leaf() target(v3, v2, default) { return width() }
report() { print(width(), leaf(), dispatch(v3, v2, default) { width() }, cpu.vector.bytes) }
apply (cpu = cpu.limit(v2)) {
    report()
    apply (cpu = cpu.limit(v4)) { report() }
    apply (cpu = cpu.limit(default)) { report() }
}
""")
        out = self.command("run").stdout
        self.assertEqual(out, b"16 16 16 16\n" * 3)
        self.assertNotIn(b"target=v3", self.command("lower").stdout)
        self.assertEqual(self.command("run", "--target=v1").stdout, out)

    def test_call_tree_directness_and_query_identity(self):
        self.source(self.profiles)
        rows = json.loads(self.command("query", "--format=json",
                                       "select caller,callee,caller_context,callee_context,dynamic from calls").stdout)
        labels = [f"target={p}" for p in ("default", "v2", "v3", "v4")]
        for caller, callee in [("scaled", "bits"), ("leaf", "scaled")]:
            selected = [r for r in rows if r["caller"] == caller and r["callee"] == callee]
            self.assertCountEqual([r["caller_context"] for r in selected], labels)
            for row in selected:
                self.assertEqual(row["caller_context"], row["callee_context"])
                self.assertFalse(row["dynamic"])
        entries = [r["callee_context"] for r in rows if r["callee"] == "leaf" and r["dynamic"]]
        self.assertCountEqual(entries, labels)
        hints = self.command("hints", "cpu").stdout
        self.assertIn(b"Dispatch selects", hints)
        self.assertIn(b"Startup selects", hints)
        sizes = self.command("hints", "size").stdout
        for profile in ("default", "v2", "v3", "v4"):
            self.assertIn(f"target={profile}".encode(), sizes)

    def test_statement_blocks_resources_and_control_flow(self):
        self.output("""
int panic reduction(int x) {
    dispatch(v3, v2, default) {
        if unlikely x < 0 { return -x }
        n = 0
        for i in 0..x { n += popcount(i) }
        return n
    }
}
translation(str x) { return x + "!" }
xs = [1, 2, 3]
n = 0
dispatch(v4, v3, v2, default) {
    for v in xs { n += reduction(v) }
    xs.append(80)
}
print(xs, n, reduction(-123), dispatch(v3, default) { translation("go") })
""", "[1, 2, 3, 80] 7 123 go!\n")
        self.command("build")
        self.emulate("qemu64", "[1, 2, 3, 80] 7 123 go!\n")

    def test_linear_transfers_across_variants(self):
        self.source("""
linear(close, fail=cleanup) struct Resource { int value; int unused }
close(Resource r) { x, _ = destruct r; print(x) }
cleanup(Resource r) { x, _ = destruct r; match print(popcount(x)) { err(_) => {} } }
new_resource(int x) { return Resource(x, 0) }
r = dispatch(v3, default) { new_resource(7) }
close(r)
dispatch(v3, default) {
    v = Resource(31, 0)
    panic("leave")
}
""")
        for args in [(), ("--target=v1",), ("--target=v3",)]:
            out = self.command("run", *args, status=1)
            self.assertEqual(out.stdout, b"7\n5\n")
            self.assertIn(b"leave", out.stderr)

    def test_runs_supported_test_variants_and_reports_skips(self):
        self.source("""
int bits(int n) target(v3, v2, default) { return popcount(n) }
test "counter" (dispatch = all_variants) {
    assert bits(42) == 3
    assert dispatch(v3, default) { bits(31) } == 5
}
test "limited" (dispatch = all_variants, cpu = cpu.limit(v2)) {
    assert target.vector.bytes == 16
}
""")
        out = self.command("test").stdout.decode().splitlines()
        for name in ("counter", "limited"):
            self.assertIn(f"PASS {name} [default]", out)
            for level in ("v2", "v3", "v4"):
                self.assertTrue(any(row in out for row in (f"PASS {name} [{level}]", f"SKIP {name} [{level}]")))
        self.assertEqual(self.command("test", "--target=v1").stdout,
                         b"PASS counter [default]\nPASS limited [default]\n")

    def test_mixed_export_tables_and_six_argument_abi(self):
        self.source("""
int _width(int a, int b) { return a if target.vector.bytes == 32 else b }
int width(int a, int b, int c, int d, int e, int f) target(v3, default) { return _width(e, f) }
int count_ones(int x) target(popcnt, default) { return popcount(x) }
int nested(int x) { return count_ones(x) }
int panic(IntegerOverflow) inc(int x) target(v3, default) { return x + 1 }
int panic(IntegerOverflow) constant_call() target(v3, default) { return inc(1) }
int panic(OutOfBounds) byte_at(int x) target(v3, default) { return (int) "abc"[x] }
int panic(CastOutOfRange) narrow(int x) target(v3, default) { return (int) (uint8) x }
int panic(OutOfBounds) inside() target(v3, default) { return byte_at(1) }
int panic(CastOutOfRange) sample_value() target(v3, default) { return narrow(1) }
""")
        (self.work / "host.c").write_text("""
#include "libprofile.h"
#include <stdio.h>

int main(void) {
    inc_result boundary = inc(INT32_MAX);
    if (boundary.tag != INC_PANIC_INTEGER_OVERFLOW || boundary.value.integer_overflow.line != 6) return 1;
    constant_call_result ordinary = constant_call();
    if (ordinary.tag != CONSTANT_CALL_OK || ordinary.value.ok != 2) return 2;
    if (inside().value.ok != 'b' || sample_value().value.ok != 1) return 3;
    if (byte_at(3).tag != BYTE_AT_PANIC_OUT_OF_BOUNDS || byte_at(-1).tag != BYTE_AT_PANIC_OUT_OF_BOUNDS) return 4;
    if (narrow(-1).tag != NARROW_PANIC_CAST_OUT_OF_RANGE || narrow(256).tag != NARROW_PANIC_CAST_OUT_OF_RANGE) return 5;
    if (byte_at(2).value.ok != 'c' || narrow(255).value.ok != 255) return 6;
    printf("%d %d %d\\n", width(1, 2, 3, 4, 5, 6), count_ones(255), nested(255));
    return 0;
}
""")
        for mode, suffix in [("archive", "a"), ("shared", "so")]:
            with self.subTest(mode=mode):
                file = f"libprofile.{suffix}"
                self.command("build", "--lib", mode, "main.q", "-o", file)
                data = (self.work / file).read_bytes()
                self.assertTrue(b".bss" in data)
                self.assertFalse(b"/sys/devices" in data)
                subprocess.run(["cc", "-std=c17", "-Wall", "-Wextra", "-Werror", "host.c",
                                f"./{file}", "-o", "host"], cwd=self.work, timeout=15, check=True)
                self.emulate("qemu64", "6 8 8\n", binary="host")
                self.emulate("max,-bmi2", "6 8 8\n", binary="host")
                self.emulate("max", "5 8 8\n", binary="host")
                self.command("build", "--target=v3", "--lib", mode, "main.q", "-o", file)
                self.assertFalse(b".bss" in (self.work / file).read_bytes())
                subprocess.run(["cc", "host.c", f"./{file}", "-o", "host"], cwd=self.work, timeout=15, check=True)
                self.emulate("qemu64", "5 8 8\n", binary="host")

    def test_main_dispatch_and_caller_count(self):
        self.source("""
main() target(v3, default) {
    print(target.vector.bytes)
}
""")
        self.command("build")
        self.emulate("qemu64", "16\n")
        self.emulate("max", "32\n")

    def test_unused_dispatch_does_not_require_runtime_facilities(self):
        self.source("""
leaf(int n) target(v3, default) { print(cpu.cores.e, popcount(n)) }
unused(int n) { dispatch(v3, default) { leaf(n) } }
print(9)
""")
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertFalse(b"/sys/devices" in image)
        self.assertFalse(b"UnsupportedCpu" in image)
        self.emulate("qemu64", "9\n")

    def test_inactive_regions_and_baseline_profiles_omit_detection(self):
        for statement in [
            "if false { dispatch(v3, default) { leaf(5) } }",
            "if unlikely false { leaf(5) }",
            "while false { dispatch(v3, default) { print(cpu.cores.e) } }",
            "apply (cpu = cpu.limit(v1)) { dispatch(v3, default) { assert true } }",
            "dispatch(default) { assert true }",
        ]:
            with self.subTest(statement=statement):
                self.source("leaf(int x) target(v3, default) { print(cpu.cores.e, popcount(x)) }\n" +
                            statement + "\nprint(17)")
                self.command("build")
                image = (self.work / "main").read_bytes()
                for marker in [b"UnsupportedCpu", b"/sys/devices", bytes.fromhex("0fa2"), bytes.fromhex("0f01d0")]:
                    self.assertFalse(marker in image, marker)
                self.emulate("qemu64,-popcnt", "17\n")

    def test_runtime_helpers_use_the_selected_profile(self):
        body = """
work(str s, list(wrap uint32) xs) { print(s.count("a"), xs.sum()) }
"""
        for levels in ("v3, default", "avx2, default", "fma, default", "default"):
            with self.subTest(levels=levels):
                self.source(body + f'dispatch({levels}) {{ work("{"abc" * 40}", {[3] * 64}) }}')
                self.command("build")
                data = (self.work / "main").read_bytes()
                self.assertFalse(b"UnsupportedCpu" in data)
                self.assertEqual(bytes.fromhex("0f01d0") in data, levels != "default")
                for model in ("qemu64", "max,-avx2", "max,-fma", "max"):
                    self.emulate(model, "40 192\n")
                if levels == "v3, default":
                    self.command("build", "--target=v3")
                    self.emulate("max,-avx2", "", status=1)
                    self.emulate("max,-popcnt", "40 192\n")

    def test_formatted_program_round_trip(self):
        self.source(self.profiles)
        expected = self.command("run").stdout
        self.command("fmt")
        self.command("fmt", "--check")
        self.assertEqual(self.command("run").stdout, expected)

    def test_cached_and_parallel_dispatch_are_reproducible(self):
        for extra in ("", "\nprint(77)", "", "\nprint(88)"):
            self.source(self.profiles + extra)
            for args in [(), ("--target=v3",), ("--target=v1",)]:
                self.command("build", *args, "-j", "3")
                image = (self.work / "main").read_bytes()
                self.command("build", *args, "-j", "1", "--no-cache", "-o", "cold")
                self.assertEqual(image, (self.work / "cold").read_bytes())
                self.command("build", *args, "-j", "2")
                self.assertEqual(image, (self.work / "main").read_bytes())

    def test_diagnostics(self):
        for source, message in [
            ("print(dispatch(v3) { 1 })", "default last"),
            ("print(dispatch(default, v3) { 1 })", "default must be the last"),
            ("print(dispatch(v2, v3, default) { 1 })", "most capable"),
            ("print(dispatch(popcnt, v2, default) { 1 })", "most capable"),
            ("dispatch(v3, v3, default) {}", "duplicate CPU variant"),
            ("dispatch(v9, default) {}", "unknown CPU"),
            ("dispatch(v3, default) prefer(512) {}", "prefer(256)"),
            ("dispatch(v3, default, prefer(256)) prefer(256) {}", "duplicate prefer"),
            ("bad() target(v3) { return 0 }", "default last"),
            ("bad() target(v3, default) target(default) { return 0 }", "duplicate CPU target"),
            ("apply(cpu = cpu.limit(popcnt)) {}", "requires an x86-64 level"),
            ("apply(cpu = cpu.limit(v2, v3)) {}", "cpu requires"),
            ("apply(cpu = v2) {}", "cpu requires"),
            ("apply(cpu = c(dispatch(avx, default) { 1 })) {}", "cpu requires"),
            ('test "x" (dispatch = all_variants, dispatch = all_variants) {}', "duplicate test dispatch"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
        body = '{ comptime if target.vector.bytes == 32 { return 1 } else { return "wrong" } }'
        self.reject(f"bad() {body}\nprint(dispatch(v3, default) {{ bad() }})", "different types")
        self.reject(f"bad() target(v3, default) {body}\nprint(bad())", "different types")
        self.reject("int bad(tainted int n) target(v3, default) { return (int) (uint8) n }", "tainted input")
