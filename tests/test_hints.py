import re
import subprocess

from support import CompilerCase, ROOT


class HintTests(CompilerCase):
    def test_one_use_eager_comprehension_suggests_a_generator(self):
        source = """for y in [n * 2 for n in 1..3] { print(y) }
print([a + 1 for a in [n for n in 1..3]])
print(sum(a for a in [n for n in 1..3]))
"""
        self.source(source)
        hint = b"List comprehension is consumed once here. Consider a generator"
        report = self.command("hints", "mem", "--no-cache", "-j1").stdout
        lines = [row for row in report.splitlines() if hint in row]
        self.assertEqual(len(lines), 3, report)
        for line, row in enumerate(lines, 1):
            self.assertIn(f"main.q:{line}".encode(), row)
        self.assertNotIn(hint, self.command("hints", "cpu").stdout)
        self.command("build", "-j4")
        cached = self.command("hints", "mem", "-j4").stdout
        self.assertEqual([row for row in cached.splitlines() if hint in row], lines)
        output = self.command("run").stdout
        self.source(source.replace("[n * 2 for n in 1..3]", "(n * 2 for n in 1..3)")
                    .replace("[n for n in 1..3]", "(n for n in 1..3)"))
        self.assertEqual(self.command("run").stdout, output)
        self.assertNotIn(hint, self.command("hints", "mem").stdout)

    def test_generator_hint_does_not_suggest_changing_collection_semantics(self):
        self.source("""saved = [n for n in 1..3]
print(saved, saved)
print([n for n in 1..3][0])
for k in {n % 2 for n in 1..4} { print(k) }
for k in {n: n for n in 1..3} { print(k) }
unroll(2) for x in [n for n in 1..3] { print(x) }
""")
        self.assertNotIn(b"List comprehension is consumed once", self.command("hints", "mem").stdout)

    def test_size_matches_emitted_bytes(self):
        programs = [
            'print("Hello, world!")',
            'f(int x) { return x * 3 }\nprint(f(4))',
            (ROOT / "tests/examples/primes.q").read_text(),
            (ROOT / "tests/perf/vector.q").read_text(),
        ]
        for index, program in enumerate(programs):
            with self.subTest(index=index):
                self.source(program)
                report = self.command("hints", "size").stdout.decode().splitlines()
                self.assertFalse((self.work / "main").exists())
                self.command("build")
                image = self.work / "main"
                parts = [int(n) for n in re.findall(r"\d+", " ".join(report[1:3]))]
                self.assertEqual(sum(parts[:-1]), image.stat().st_size)
                self.assertIn(f"executable   {image.stat().st_size} bytes", report[0])
                image.unlink()

    def test_identical_instances_share_code(self):
        self.source("id(x) { return x }\nprint(id(1), id((uint32) 2))")
        report = self.command("hints", "size").stdout
        self.assertIn(b"id   2 instances   1 retained", report)
        self.assertIn(b"shared with id(", report)
        self.assertRegex(report, rb"merged bytes [1-9]")
        self.assertEqual(self.command("run").stdout, b"1 2\n")

    def test_similar_code_keeps_distinct_relocations(self):
        a = "a(int x) { return x + 2 }"
        b = "b(int x) { return x + 4 }"
        first = 'first(int x) { print("abc", a(x)) }'
        second = 'second(int x) { print("def", b(x)) }'
        self.output("\n".join([a, b, first, second, "first(1)", "second(2)"]), "abc 3\ndef 6\n")
        self.assertNotIn(b"shared with", self.command("hints", "size").stdout)

    def test_required_features_match_machine_code(self):
        self.source('print(42)')
        self.assertIn(b"Required extensions above x86-64-v1   none", self.command("hints", "cpu").stdout)
        self.source('bits(int x) { return popcount(x) }\nprint(bits(9))')
        self.assertIn(b"Required extensions above x86-64-v1   POPCNT", self.command("hints", "cpu").stdout)
        self.assertIn(b"Required extensions above x86-64-v1   none",
                      self.command("hints", "cpu", "--target=v1").stdout)

    def test_memory_layout_and_cost(self):
        self.source("struct Row { int8 tag; int64 total; int8 status }\nxs = [1, 2]\nxs.append(3)\nprint(xs)")
        report = self.command("hints", "mem").stdout
        self.assertIn(b"Row   24 bytes   alignment 8   padding 14", report)
        self.assertIn(b"list(int), 4 bytes per element", report)
        self.assertIn(b"frame", report)
        self.assertIn(b"allocation", report)

    def test_scalar_calls_do_not_link_runtime(self):
        self.source("id(int x) { return x }\nint main() { return id(37) }")
        report = self.command("hints", "size").stdout
        self.assertIn(b"Runtime code 0   runtime constants 0", report)
        self.command("build")
        image = self.work / "main"
        self.assertLess(image.stat().st_size, 300)
        self.assertNotIn(b"WriteFailed", image.read_bytes())
        result = subprocess.run([image], capture_output=True, timeout=5)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (37, b"", b""))

    def test_scalar_helpers_link_only_for_reachable_operations(self):
        self.source("f(int x) { return x * 3 }\nprint(f(10))")
        self.command("build")
        image = (self.work / "main").read_bytes()
        self.assertLess(len(image), 1000)
        self.assertNotIn(b"StackOverflow", image)
        self.assertNotIn(b"OutOfMemory", image)
        self.assertNotIn(b"IntegerOverflow", image)
        self.assertEqual(self.command("run").stdout, b"30\n")
        with open("/dev/full", "wb") as full:
            p = subprocess.run([self.work / "main"], stdout=full, stderr=subprocess.PIPE, timeout=5)
            self.assertEqual((p.returncode, p.stderr), (1, b"err at line 2: WriteFailed\n"))
        self.source("f(int x) { return x * 3 }\nprint(f(1000000000))")
        self.command("build")
        self.assertIn(b"IntegerOverflow", (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", status=1).stderr, b"panic at line 1: IntegerOverflow\n")

    def test_scalar_arguments_across_many_registers(self):
        for count in [1, 2, 4, 7, 13, 17, 64]:
            names = [f"p{i}" for i in range(count)]
            params = ", ".join("int " + name for name in names)
            args = ", ".join(str(i + 1) for i in range(count))
            total = " + ".join(f"{name} * {j + 3}" for j, name in enumerate(names))
            expected = sum((i + 1) * (i + 3) for i in range(count))
            self.output(f"add({params}) {{ return {total} }}\nprint(add({args}))", f"{expected}\n")

    def test_switching_between_native_calling_conventions(self):
        source = "square(int x) { return x * x }\nmain() { print(square(8)) }"
        self.output(source, "64\n")
        with_list = source.replace("print(square(8))", "xs = [square(8)]; print(xs)")
        self.output(with_list, "[64]\n")
        self.output(source, "64\n")
        self.assertIn(b"Runtime code", self.command("hints", "size").stdout)
