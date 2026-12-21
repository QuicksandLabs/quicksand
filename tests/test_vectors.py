import os
import shutil
import subprocess

from perf.run import SEED, TASKS, reference
from support import CompilerCase, ROOT


class TargetTests(CompilerCase):
    def run_model(self, model, output, supported=True, stdin=b""):
        emulator = os.environ.get("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            self.skipTest("qemu-x86_64 is unavailable")
        result = subprocess.run([emulator, "-cpu", model, self.work / "main"], timeout=10,
                                capture_output=True, input=stdin)
        self.assertEqual(result.returncode, 0 if supported else 1, result.stderr)
        self.assertEqual(result.stdout, output if supported else b"")
        if not supported:
            self.assertIn(b"UnsupportedCpu", result.stderr)

    def test_default_is_avx2(self):
        self.source("print(32)")
        self.command("build")
        compiled = (self.work / "main").read_bytes()
        self.assertIn(b"x86-64-v3", compiled)
        self.assertIn(b"target x86-64-v3, vector width 32", self.command("lower").stdout)
        self.command("build", "--target", "v3")
        self.assertEqual((self.work / "main").read_bytes(), compiled)
        self.command("build", "--target=x86-64-v3")
        self.assertEqual((self.work / "main").read_bytes(), compiled)

    def test_target_diagnostics(self):
        self.source("print(0)")
        self.assertIn(b"duplicate", self.command("build", "--target=v1", "--target=v2", status=1).stderr)
        for target in ["", "v0", "v5", "v23", "x86-64", "x86-64-v33", "unknown"]:
            self.assertIn(b"CPU target", self.command("build", "--target=" + target, status=1).stderr)
        self.assertIn(b"CPU target", self.command("build", "--target", status=1).stderr)
        self.assertFalse((self.work / "main").exists())

    def test_legacy_targets(self):
        self.source((ROOT / "tests/perf/vector.q").read_text())
        for target in ["v1", "v2", "v3"]:
            with self.subTest(target=target):
                result = self.command("run", "--target=x86-64-" + target, stdin=b"1\n12345\n23\n")
                self.assertEqual(result.stdout, b"1910783854\n")

    def test_vector_benchmarks_match_reference(self):
        self.source((ROOT / "tests/perf/vector.q").read_text())
        for target in ["v1", "v3"]:
            self.command("build", f"--target={target}")
            for size in (1, 17, 65536):
                for task, expected in reference(size, range(len(TASKS))).items():
                    with self.subTest(target=target, size=size, task=task):
                        proc = subprocess.run([self.work / "main"], check=True, timeout=10,
                                              input=f"{task}\n{size}\n{SEED}\n".encode(), capture_output=True)
                        self.assertEqual(proc.stdout, expected)
                        self.assertEqual(proc.stderr, b"")

    def test_startup_guard_on_emulated_cpus(self):
        self.source((ROOT / "tests/perf/vector.q").read_text())
        for level in [1, 2, 3]:
            self.command("build", *([f"--target=v{level}"] if level < 3 else []))
            for available, model in [(1, "qemu64"), (2, "Nehalem"), (3, "max")]:
                with self.subTest(level=level, model=model):
                    self.run_model(model, b"1910783854\n", level < 3 or available >= 3, b"1\n12345\n23\n")
        for model, supported in [("max,-avx2", False), ("max,-xsave", False), ("max,-movbe,-bmi2", True)]:
            with self.subTest(model=model):
                self.run_model(model, b"1910783854\n", supported, b"1\n12345\n23\n")

    def test_simple_output_needs_no_cpu_probe(self):
        for source, expected in [
            ('print("Hello, world!")', b"Hello, world!\n"),
            ('scale(int x) { return x * 3 }\nprint(scale(10))', b"30\n"),
            ('unused(int x) { return popcount(x) }\nprint(17)', b"17\n"),
        ]:
            self.source(source)
            self.command("build")
            image = (self.work / "main").read_bytes()
            self.assertNotIn(b"UnsupportedCpu", image)
            self.run_model("qemu64,-popcnt", expected)

    def test_unit_search_does_not_link_byte_vector_kernels(self):
        self.source("""
raw = read_line(stdin)
wide = utf16(raw)
print(wide.count("λ"), wide.endswith("A"), wide[-1])
""")
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertNotIn(b"UnsupportedCpu", image)
        self.run_model("qemu64,-popcnt", b"300 true 65\n", stdin=("λ" * 300 + "A\n").encode())

    def test_intrinsic_guards_are_independent(self):
        for name, needed, other, answer in [
            ("popcount", "popcnt", "bmi1", 2),
            ("lzcnt", "abm", "popcnt", 28),
            ("tzcnt", "bmi1", "abm", 1),
        ]:
            with self.subTest(name=name):
                self.source(f"count(int x) {{ return {name}(x) }}\nprint(count(10))")
                self.command("build")
                output = f"{answer}\n".encode()
                self.run_model(f"max,-avx2,-{other}", output)
                self.run_model(f"max,-{needed}", output, False)
                if name == "popcount":
                    self.run_model("Nehalem", output)

    def test_numeric_collection_operations_do_not_require_text_simd(self):
        self.source("""xs = [5, 2, -1, 9, 2]
ys = copy(xs)
xs.sort()
print(xs[0], xs[4], xs.min(), xs.max(), xs.sum(), xs.count(2), xs.index(9))
print(xs != ys, xs == [-1, 2, 2, 5, 9], 2 in xs, 3 not in ys)
print(xs[::-1].sum(), xs[::2].sum(), xs[::-1].index(2))
""")
        self.command("build")
        self.assertNotIn(b"UnsupportedCpu", (self.work / "main").read_bytes())
        self.run_model("qemu64,-popcnt", b"-1 9 -1 9 17 2 4\ntrue true true true\n17 10 2\n")

    def test_non_search_string_operations_do_not_require_avx2(self):
        self.source(r'''print("  Hello! ".strip().upper(), ascii("TEST").lower())
print("one\r\ntwo".lines().join(":"))
print((uint8) 65 in "ABC", (uint8) 68 not in "ABC")
''')
        self.command("build")
        self.assertNotIn(b"UnsupportedCpu", (self.work / "main").read_bytes())
        self.run_model("qemu64,-popcnt", b"HELLO! test\none:two\ntrue true\n")

    def test_short_strings_omit_probe(self):
        self.source(r'''check(str text) {
    print(text == "red", text.startswith("r"), text.endswith("d"), "ed" in text)
    print(text.index("d"), text.count("e"), text.replace("e", "oa"), text.split("e").join("/"))
    print(utf8(text), ascii(text))
}
main() { check("red") }
''')
        for flags in [(), ("--target=v1",), ("--target=v3",)]:
            self.command("build", *flags)
            data = (self.work / "main").read_bytes()
            for part in [b"UnsupportedCpu", bytes.fromhex("0fa2"), bytes.fromhex("0f01d0")]:
                self.assertNotIn(part, data)
            self.run_model("qemu64,-popcnt", b"true true true true\n2 1 road r/d\nred red\n")

    def test_text_dispatch_and_explicit_target(self):
        text = "ab" * 80
        self.source(f'''x = "{text}"
print(x == x, x.startswith(x), x.endswith(x), "bb" not in x)
print(x.index("ba"), x.count("ab"), x.replace("ab", "y").len(), x.split("a").len())
print(utf8(x).len(), ascii(x).len())
''')
        expected = b"true true true true\n1 80 80 81\n160 160\n"
        for flags in [(), ("--target=v3",), ("--target=v1",), ()]:
            with self.subTest(flags=flags):
                self.command("build", *flags)
                image = (self.work / "main").read_bytes()
                fixed = flags == ("--target=v3",)
                self.assertEqual(b"UnsupportedCpu" in image, fixed)
                self.assertEqual(bytes.fromhex("0f01d0") in image, flags != ("--target=v1",))
                self.run_model("qemu64", expected, not fixed)
                self.run_model("max,-xsave", expected, not fixed)
                self.run_model("max,-avx2", expected, not fixed)
                self.run_model("max", expected)
                self.command("build", *flags, "--no-cache", "-o", "fresh")
                self.assertEqual(image, (self.work / "fresh").read_bytes())

    def test_exact_text_vector_thresholds(self):
        for expression, threshold in [
            ('x.count("a")', 64), ('"aa" in x', 65), ('x.index("ab") ?? -1', 65),
            ('x.split("abc").len()', 66), ('x.replace("aa","b")', 65),
            ('x == x', 32), ('x.startswith(x)', 32), ('x.endswith(x)', 32),
            ('utf8(x).len()', 64), ('ascii(x).len()', 64)
        ]:
            for size in [threshold - 1, threshold]:
                with self.subTest(operation=expression, size=size):
                    self.source(f'if true {{\n    x = "{"a" * size}"\n    print({expression})\n}}')
                    self.command("build", "--target=v3")
                    image = (self.work / "main").read_bytes()
                    self.assertEqual(b"UnsupportedCpu" in image, size >= threshold)
                    expected = self.command("run", "--target=v1").stdout
                    self.run_model("qemu64", expected, size < threshold)
                    self.run_model("max", expected)

    def test_formatted_widths_avoid_unused_text_instructions(self):
        self.source("""
show(uint64 amount, int8 code) heap(0) {
    print(f"value={amount}".count("1"), f"tag={code}".endswith("8"))
}
show(18446744073709551615, -128)
""")
        for args in [(), ("--target=v3",)]:
            self.command("build", *args)
            image = (self.work / "main").read_bytes()
            self.assertNotIn(b"UnsupportedCpu", image)
            self.assertNotIn(bytes.fromhex("0f01d0"), image)
            self.run_model("qemu64,-popcnt,-abm", b"3 true\n")

    def test_text_dispatch_recomputed_on_caller_edit(self):
        for size in [4, 128, 5]:
            self.source('count(str s) { return s.count("a") }\nmain() { print(count("' + "a" * size + '")) }')
            self.command("build")
            image = (self.work / "main").read_bytes()
            self.assertEqual(bytes.fromhex("0f01d0") in image, size >= 64)
            self.run_model("qemu64", f"{size}\n".encode())
            self.command("build", "--no-cache", "-o", "fresh")
            self.assertEqual(image, (self.work / "fresh").read_bytes())

    def test_only_large_wrapping_sums_require_avx2(self):
        for width in (8, 16, 32, 64):
            length = 128 * 8 // width
            for n in (length - 1, length, length + 1, 2):
                with self.subTest(width=width, n=n):
                    self.source(f"""total(list(wrap uint{width}) xs) {{ return xs.sum() }}
main() {{ print(total({[1] * n})) }}
""")
                    self.command("build")
                    image = (self.work / "main").read_bytes()
                    self.assertEqual(b"UnsupportedCpu" in image, n >= length)
                    self.run_model("max,-avx2", f"{n}\n".encode(), n < length)
                    self.run_model("max", f"{n}\n".encode())
                    self.command("build", "--no-cache", "-o", "cold")
                    self.assertEqual(image, (self.work / "cold").read_bytes())

    def test_checked_and_float_sums_do_not_require_avx2(self):
        for name in ["int8", "uint8", "int16", "uint16", "int", "uint32", "int64", "uint64", "float", "double"]:
            with self.subTest(name=name):
                items = [0, 1, 2, 3] * 20
                self.source(f"list({name}) xs = {items}\nprint(xs.sum(), xs[::-2].sum())")
                self.command("build")
                self.assertNotIn(b"UnsupportedCpu", (self.work / "main").read_bytes())
                result = b"120.0 80.0\n" if name in {"float", "double"} else b"120 80\n"
                self.run_model("qemu64,-popcnt", result)

    def test_native_fma_does_not_require_avx2(self):
        self.source("f(double x) { return fma(x, x, x) }\nprint(f(3.0))")
        self.command("build")
        self.run_model("max,-avx2", b"12.0\n")
        self.run_model("max,-fma", b"", False)
        self.run_model("max,-xsave", b"", False)

    def test_checked_reductions_preserve_intermediate_overflow(self):
        for width in [8, 16, 32, 64]:
            high = (1 << (width - 1)) - 1
            low = -1 - high
            for items in [[high, 1, -1], [low, -1, 1]]:
                data = [0] * 127 + items + [0] * 129
                self.fails(f"list(int{width}) xs = {data}\nprint(xs.sum())", "IntegerOverflow")

    def test_emitted_inactive_code_has_no_startup_requirement(self):
        cases = [
            "if false { return popcount(x) }\nreturn 3",
            "if true { return 3 } else { return lzcnt(x) }",
            "if unlikely false { return tzcnt(x) }\nreturn 3",
            "if false { print(cpu.cache.l1d.size) }\nreturn 3",
            "if false { print(cpu.cores.p) }\nreturn 3",
            'if false { print("a".count("a")) }\nreturn 3',
            "while false { print(popcount(x)) }\nreturn 3",
            "return 3 if true else popcount(x)",
            "if false && x == 42 { return popcount(x) }\nreturn 3",
            "if 1 > 2 > x { return popcount(x) }\nreturn 3",
            "if (x == 42 if false else false) { return popcount(x) }\nreturn 3",
            'if "abc".len() == 0 { return popcount(x) }\nreturn 3',
            'if "ba" in "ab" { return popcount(x) }\nreturn 3',
            'if "a" == "c" { return popcount(x) }\nreturn 3',
            "if false { print(fma(1.0, (double)x, 2.0)) }\nreturn 3",
            "if false { v = float8(1,2,3,4,5,6,7,8); print((v * v).sum()) }\nreturn 3",
            "if false { xs = [1,2]; print(xs, popcount(x)) }\nreturn 3",
        ]
        for body in cases:
            with self.subTest(body=body):
                self.source("calc(int x) { " + body + " }\nprint(calc(42))")
                self.command("build")
                image = (self.work / "main").read_bytes()
                self.assertNotIn(b"UnsupportedCpu", image)
                self.assertNotIn(bytes.fromhex("0fa2"), image)
                if "popcount(" in body:
                    self.assertIn(bytes.fromhex("0fb8"), image)
                self.run_model("qemu64,-popcnt,-abm", b"3\n")

    def test_short_circuit_and_shared_target(self):
        for condition in ["false && popcount(x) > 2", "true || tzcnt(x) > 3", "1 > 2 > popcount(x)"]:
            with self.subTest(condition=condition):
                self.source(f"choice(int x) {{ return {condition} }}\nprint(choice(7))")
                self.command("build")
                self.run_model("qemu64,-popcnt,-abm", b"true\n" if "true" in condition else b"false\n")
        program = """leaf(int x) { return popcount(x) }
caller(int x) {
    if false { return leaf(x) }
    if x == 9 { return leaf(x) }
    return 3
}
print(caller(int.parse(read_line(stdin))))
"""
        self.source(program)
        self.command("build")
        self.run_model("max,-popcnt", b"", False, b"9\n")
        self.run_model("max", b"2\n", True, b"9\n")
        self.run_model("max", b"3\n", True, b"10\n")

    def test_cached_reachability_matches_direct(self):
        program = """leaf(int x) { return popcount(x) }
caller(int x) { if unlikely FLAG { return leaf(x) }
    return 3
}
main() { print(caller(NUM)) }
"""
        for flag, num in [("false", "42"), ("false", "24"), ("true", "24"), ("true", "42"), ("false", "42")]:
            with self.subTest(flag=flag, num=num):
                self.source(program.replace("FLAG", flag).replace("NUM", num))
                self.command("build")
                actual = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j1", "-o", "uncached")
                self.assertEqual((self.work / "uncached").read_bytes(), actual)
                self.run_model("qemu64,-popcnt", b"3\n", flag == "false")

    def test_proved_branch_does_not_force_an_extension(self):
        for source, expected in [
            ('probe(int x) { if x < 0 { return popcount(x) }\nreturn 4 }\nprint(probe(3))', b"4\n"),
            ('gate(bool a, int x) { if a { return lzcnt(x) }\nreturn 7 }\nprint(gate(false, 9))', b"7\n"),
            ('twice(int x) { return x + x }\nprobe(int x) { if x != 6 { return tzcnt(x) }\nreturn 4 }\nprint(probe(twice(3)))', b"4\n"),
            ('neg(int x) { return x < 0 }\nprobe(int x) { if neg(x) { return popcount(x) }\nreturn 5 }\nprint(probe(9))', b"5\n"),
            ('probe(int x) { if x <= 1 { print(cpu.cores.p) }\nreturn 4 }\nprint(probe(3))', b"4\n"),
            ('probe(int x) { if x < 0 { return popcount(x) }\nreturn 9 }\nprint(probe(1), probe(9))', b"9 9\n"),
            ('probe(list(int) x) { if x.len() > 2 { return popcount(x[0]) }\nreturn 4 }\nprint(probe([42]))', b"4\n"),
            ('probe(str x) { if x.len() != 4 { return popcount(x.len()) }\nreturn 4 }\nprint(probe("four"))', b"4\n"),
            ('probe(uint8 x) { if x > 10 { return popcount(x) }\nreturn (uint8) 7 }\nprint(probe(9))', b"7\n"),
            ('x = 3\nif x < 0 { print(popcount(x)) }\nprint(4)', b"4\n"),
            ('probe(int x) { if x > 0 { return 4 }\nreturn lzcnt(x) }\nprint(probe(8))', b"4\n"),
            ('f(int x) { if x == 0 { return popcount(x) }\nreturn 9 }\nprint(f(-1), f(1))', b"9 9\n"),
        ]:
            with self.subTest(program=source):
                self.source(source)
                self.command("build", "-j4")
                image = (self.work / "main").read_bytes()
                self.assertNotIn(b"UnsupportedCpu", image)
                self.assertNotIn(bytes.fromhex("0fa2"), image)
                hints = self.command("hints", "cpu").stdout
                self.assertNotIn(b"load startup CPU data", hints)
                self.assertIn(b"Required extensions above x86-64-v1   none", hints)
                self.run_model("qemu64,-popcnt,-abm", expected)

    def test_range_change_updates_guard_and_machine_code(self):
        template = """pick(int n) {
    if n < 0 { return popcount(n) }
    return n
}
relay(int n) { return pick(n) }
print(relay(ARG))
"""
        for actual, guard in [("1", False), ("-1", True), ("1", False), ("-4", True), ("0", False)]:
            with self.subTest(actual=actual):
                self.source(template.replace("ARG", actual))
                self.command("build", "-j4")
                image = (self.work / "main").read_bytes()
                self.assertEqual(b"UnsupportedCpu" in image, guard)
                answer = (int(actual) & (2**32 - 1)).bit_count() if guard else int(actual)
                output = f"{answer}\n".encode()
                self.run_model("max,-popcnt", output, not guard)
                self.run_model("max", output)
                self.command("build", "--no-cache", "-j1", "-o", "fresh")
                self.assertEqual(image, (self.work / "fresh").read_bytes())

    def test_inconclusive_analysis_preserves_guard(self):
        self.source("f(int x) { if x < 0 { return popcount(x) }\nreturn 5 }\nprint(f(3))")
        self.command("build", "--proof-budget", "0")
        self.run_model("max,-popcnt", b"", False)
        self.command("build")
        self.run_model("max,-popcnt", b"5\n")
        self.source("f(int x) { if x < 0 { return popcount(x) }\nreturn 5 }\nprint(f(3), f(-1))")
        self.command("build")
        self.run_model("max,-popcnt", b"", False)
        self.run_model("max", b"5 32\n")

    def test_loop_backedge_and_length_change_invalidate_first_iteration(self):
        for source in [
            "n = 0\nwhile n < 5 { if n == 4 { print(popcount(n)) }\nn++ }",
            "xs = [3]\nxs.append(4)\nif xs.len() == 2 { print(popcount(xs[1])) }",
            "n = 1\nif n == 1 { n = 4 }\nif n == 4 { print(popcount(n)) }"
        ]:
            with self.subTest(program=source):
                self.source(source)
                self.command("build")
                self.run_model("max,-popcnt", b"", False)
                self.run_model("max", b"1\n")
