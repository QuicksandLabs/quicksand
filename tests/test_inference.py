import re
import subprocess

from support import CompilerCase


def transform(index):
    return f"step{index}(int x) {{ return x + {index} }}"


def steps(count, reverse=False):
    names = range(count - 1, -1, -1) if reverse else range(count)
    lines = [transform(k) for k in names]
    lines.append("x = 0")
    lines.extend(f"x = step{k}(x)" for k in range(count))
    lines.append("print(x)")
    return "\n".join(lines) + "\n"


class InferenceTests(CompilerCase):
    def check_build(self, *flags, parallel, expected, layouts=None):
        serial = self.work / "serial"
        self.command("build", "-j1", "--no-cache", "-o", serial, *flags)
        result = self.command("build", "-j4", "--timings", *flags)
        self.assertIn(f"parallel inference {parallel}\n".encode(), result.stderr)
        if layouts is not None:
            self.assertIn(f"register layouts {layouts}\n".encode(), result.stderr)
        self.assertEqual((self.work / "main").read_bytes(), serial.read_bytes())
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=10), expected)
        return tuple(map(int, re.search(rb"reused syntax (\d+) +checked (\d+) +encoded (\d+)",
                                        result.stderr).groups()))

    def test_declaration_batch_boundaries(self):
        for count in (1, 31, 32, 33, 65, 127):
            with self.subTest(count=count):
                self.source(steps(count))
                total = count * (count - 1) // 2
                self.check_build("--no-cache", parallel=count if count >= 32 else 0,
                                 expected=f"{total}\n".encode())

    def test_scalar_edits_preserve_deterministic_inference(self):
        text = steps(193)
        self.source(text)
        self.assertEqual(self.check_build(parallel=193, expected=b"18528\n"), (0, 0, 0))
        self.source(text.replace("x + 90 ", "x + 93 "))
        hits = self.check_build(parallel=193, expected=b"18531\n", layouts=192)
        self.assertEqual(hits[:2], (192, 193))
        self.assertGreaterEqual(hits[2], 192)
        self.assertIn(b"cache hit", self.command("build", "--timings", "-j2").stderr)

    def test_insert_reorder_remove_declarations(self):
        self.source(steps(90))
        self.check_build(parallel=90, expected=b"4005\n")
        for count, backwards, hits in ((91, False, 90), (91, True, 91), (87, False, 87)):
            with self.subTest(count=count, backwards=backwards):
                self.source(steps(count, backwards))
                value = count * (count - 1) // 2
                restored = self.check_build(parallel=count, expected=f"{value}\n".encode())
                self.assertEqual(restored[1], hits)
                if count == 91 and not backwards:
                    self.assertEqual(restored[2], hits)

    def test_mixed_body_runs(self):
        lines = ["pass_through(x) { return x }"]
        for k in range(48):
            lines.append(f"a{k}(int x) {{ if x > 0 {{ return x - 1 }}; return x + 1 }}")
        lines.append("add(int x) { return a0(x) + pass_through(1) }")
        for k in range(48):
            lines.append(f"b{k}(int x) {{ return x if x > 5 else 5 }}")
        lines.append("duplicate(int x) { return x + x }")
        for k in range(48):
            lines.append(f"c{k}(double x) {{ return x * 2.0 }}")
        lines += ["x = add(9)", "y = 1.5"]
        for k in range(48):
            lines += [f"x = b{k}(a{k}(x))", f"y = c{k}(y) / 2.0"]
        lines.append("print(x, y, duplicate(x))")
        self.source("\n".join(lines))
        for target in ("v1", "v3"):
            self.check_build("--no-cache", f"--target={target}", parallel=145, expected=b"5 1.5 10\n")

    def test_parallel_failures_select_earliest_source(self):
        self.source(steps(191))
        self.command("build", "-j4")
        text = steps(191)
        for k in (19, 33, 65, 96, 123, 159, 190):
            text = text.replace(transform(k), f"step{k}(int x) {{ return x + true }}")
        self.source(text)
        expected = self.command("build", "--no-cache", "-j1", status=1).stderr
        self.assertIn(b":20:", expected)
        self.assertIn(b"incompatible types", expected)
        for workers in (2, 8, 4, 6, 3, 8):
            self.assertEqual(self.command("build", f"-j{workers}", status=1).stderr, expected)
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=10), b"18145\n")

    def test_token_fingerprint_handles_long_payloads(self):
        for size in (251, 252, 253, 1024):
            self.source(steps(40) + f'print("{"m" * size}")\n')
            hits = self.check_build(parallel=40, expected=b"780\n" + b"m" * size + b"\n")
            self.assertEqual(hits[1], 0 if size == 251 else 40)

    def test_line_invariant_leaf_fragments_skip_reencoding(self):
        text = "\n".join(f"same{i}(int x) {{ return x }}" for i in range(96))
        text += "\nx = 17\n" + "\n".join(f"x = same{i}(x)" for i in range(96)) + "\nprint(x)"
        self.source(text)
        self.check_build(parallel=96, expected=b"17\n", layouts=0)
        self.source("\n\n" + text)
        reused = self.check_build(parallel=96, expected=b"17\n", layouts=96)
        self.assertEqual(reused, (96, 97, 96))

    def test_failing_leaf_reports_moved_line(self):
        lines = [f"times_two{i}(int x) {{ return x * 2 }}" for i in range(80)]
        calls = [f"x = times_two{i}(x)" for i in range(80)]
        text = "\n".join(lines + ["x = 1"] + calls + ["print(x)"])
        self.source(text)
        self.assertIn(b"panic at line 31:", self.command("run", status=1).stderr)
        self.source("\n\n" + text)
        warmed = self.command("run", "--timings", "-j8", status=1)
        self.assertIn(b"register layouts 80\n", warmed.stderr)
        self.assertIn(b"panic at line 33:", warmed.stderr)
        self.command("build", "-j8")
        cold = self.work / "cold"
        self.command("build", "-j1", "--no-cache", "-o", cold)
        self.assertEqual((self.work / "main").read_bytes(), cold.read_bytes())

    def test_signed_unsigned_and_spilled_arguments(self):
        functions = []
        expressions = []
        for index in range(36):
            functions += [
                f"frac{index}(double x) {{ return x * 1.5 }}",
                f"limit{index}(int x) {{ return x > {index} }}",
                f"bits{index}(unsigned int x) {{ return (x ^ {index}) & 255 }}",
                f"wide{index}(long x) {{ return x + {index} }}",
            ]
            expressions.append(f"print(frac{index}(2.0), limit{index}(4), bits{index}(123), wide{index}(87))")
        total = "sum9(int a, int b, int c, int d, int e, int f, int g, int h, int i)"
        functions.append(total + " { return (a+b) + (c+d) + (e+f) + (g+h) + i }")
        expressions.append("print(sum9(1,2,3,4,5,6,7,8,9))")
        text = "\n".join(functions + expressions)
        self.source(text)
        baseline = self.command("run", "-j1", "--no-cache").stdout
        self.assertTrue(baseline.endswith(b"45\n"))
        self.assertEqual(len(baseline.splitlines()), 37)
        self.check_build(parallel=145, expected=baseline)
        self.source("\n" + text)
        self.check_build(parallel=145, expected=baseline)
