import os
import re
import subprocess

from support import CompilerCase


class Output(CompilerCase):
    def test_basic_print_does_not_link_unused_handlers(self):
        for source, expected, output in [
            ('n = [1, 2]\nprint(n)', b"[1, 2]\n", b"rt_print_packed_i32"),
            ('n = [1, 2]\nprint(n.sum())', b"3\n", b"rt_print_word"),
            ('x = [true, false]\nprint(x[1])', b"false\n", b"rt_print_flag"),
            ('x = ["alpha", "beta"]\nprint(x[1])', b"beta\n", b"rt_print_whole"),
            ('a = {"one": 1, "two": 2}\nprint(a)', b"{one: 1, two: 2}\n", b"rt_print_static_text_table"),
        ]:
            with self.subTest(source=source):
                self.source(source)
                assembly = self.command("build", "--asm").stdout
                self.assertEqual(self.command("run").stdout, expected)
                self.assertIn(b"\n" + output + b":", assembly)
                for helper in (b"real_text", b"format_real", b"print_wide", b"cleanup_entry", b"rt_leave"):
                    self.assertNotIn(b"\n" + helper + b":", assembly)

    def test_scalar_lists_print_without_value_descriptors(self):
        self.source("""
show(int n) {
    list(int8) a = [-128, 127]
    list(uint8) b = [0, 255]
    list(int16) c = [-32768, 32767]
    list(uint16) d = [65535]
    list(int32) e = [-2147483648, 2147483647]
    list(uint32) f = [4294967295]
    list(int64) g = [-9223372036854775808, 9223372036854775807]
    list(uint64) h = [18446744073709551615]
    list(float) i = [-3.5, 1.25]
    list(double) j = [2.5]
    list(bool) k = [x % 2 == 0 for x in 1..n]
    list(int) empty = []
    print(a,b,c,d,e,f,g,h,i,j,empty,sep="|")
    print(k,sep="|")
}
show(300)
""")
        expected = (
            b"[-128, 127]|[0, 255]|[-32768, 32767]|[65535]|"
            b"[-2147483648, 2147483647]|[4294967295]|"
            b"[-9223372036854775808, 9223372036854775807]|[18446744073709551615]|"
            b"[-3.5, 1.25]|[2.5]|[]\n["
            + b", ".join([b"false", b"true"] * 150) + b"]\n"
        )
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            for kind in (b"bool", b"i8", b"u8", b"i16", b"u16", b"i32", b"u32", b"i64", b"u64", b"f32", b"f64"):
                self.assertIn(b"<rt_print_packed_" + kind + b">", asm)
            self.assertNotIn(b"<rt_print_list>", asm)
            self.assertNotIn(b"<rt_print_reals>", asm)
            if level <= 3:
                self.assertEqual(self.command("run", target).stdout, expected)
            image = (self.work / "main").read_bytes()
            self.command("build", target, "-j4")
            self.assertEqual((self.work / "main").read_bytes(), image)

    def test_print_packed_failure_preserves_line_and_write_reason(self):
        self.source("""
show(int n) {
    xs = [x for x in 1..n]
    print(xs)
}
show(300)
""")
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"<rt_print_packed_i32>", listing)
        with open("/dev/full", "wb") as sink:
            result = subprocess.run([self.work / "main"], stdout=sink, stderr=subprocess.PIPE, timeout=10)
        self.assertEqual((result.returncode, result.stderr), (1, b"err at line 4: WriteFailed\n"))
        reader, writer = os.pipe()
        try:
            os.close(reader)
            result = subprocess.run([self.work / "main"], stdout=writer, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, b"err at line 4: WriteFailed\n"))
        finally:
            os.close(writer)

    def test_contiguous_slice_output_failure_keeps_reason(self):
        self.source("""
show(int n) {
    xs = [i for i in 1..n]
    selected = xs[1:]
    print(selected)
}
show(300)
""")
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"<rt_view_borrowed_words>", listing)
        self.assertNotIn(b"<rt_snapshot_unique_span>", listing)
        self.assertNotIn(b"<rt_view_packed>", listing)
        self.assertNotIn(b"<rt_move_view_packed>", listing)
        self.assertIn(b"<rt_print_packed_i32>", listing)
        reader, writer = os.pipe()
        try:
            os.close(reader)
            result = subprocess.run([self.work / "main"], stdout=writer, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, b"err at line 5: WriteFailed\n"))
        finally:
            os.close(writer)

    def test_plain_row_print_loan_failure_keeps_reason_and_cleanup(self):
        self.source("""
struct Row { int x; double y }
soa xs=[Row(1,2.5),Row(3,4.5)]
print(xs,xs[0])
""")
        listing=self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_new_unique_rows>", listing)
        self.assertNotIn(b"<rt_rows_", listing)
        reader, writer = os.pipe()
        try:
            os.close(reader)
            result=subprocess.run([self.work / "main"], stdout=writer, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1,b"err at line 4: WriteFailed\n"))
        finally:
            os.close(writer)

    def test_scalar_print_arguments_do_not_require_full_value_slots(self):
        self.source("""
show(list(int) values, int n) {
    x = values[n]
    print(x, x < 0, x / 2.0, (uint64)42)
}
show([3,-7,11],1)
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                report = self.command("stack", target).stdout
                frame = re.search(rb"show: frame (\d+) bytes", report)
                self.assertIsNotNone(frame)
                self.assertLessEqual(int(frame[1]), 304)
                asm = self.command("build", "--asm", "--no-cache", target).stdout
                for helper in (b"rt_print_word", b"rt_print_flag", b"rt_print_float"):
                    self.assertIn(b"<" + helper + b">", asm)
                self.assertNotIn(b"allocate_value:\n", asm)
                self.assertNotIn(b"<rt_new_packed>", asm)
                for helper in (b"release", b"rt_new_unique_packed"):
                    entry = re.search(rb"(?m)^" + helper + rb":\n([0-9a-f]+)", asm)
                    self.assertIsNotNone(entry)
                    self.assertEqual(int(entry[1], 16) % 8, 0)
                if level <= 3:
                    self.assertEqual(self.command("run", target).stdout, b"-7 true -3.5 42\n")
                first = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), first)

    def test_whole_literal_print_uses_only_the_existing_length_header(self):
        self.source(r"""
show(list(int) xs, int i) {
    print("pre\x00fix", xs[i], "", sep="|", end="")
}
show([7],0)
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                asm = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertIn(b"<rt_print_whole>", asm)
                self.assertNotIn(b"\nrt_text:", asm)
                self.assertNotIn(b"\nrt_print_text:", asm)
                if level <= 3:
                    self.assertEqual(self.command("run", target).stdout, b"pre\x00fix|7|")
                first = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), first)

    def test_literal_used_by_other_operations_keeps_its_view(self):
        self.source("""
show(list(int) xs, bool reverse) {
    mut label = "ab"
    if reverse { label = "xyz" }
    print(xs[0], label, label[:], label[1:], sep="/", end="!")
}
show([7],false)
show([8],true)
""")
        self.assertEqual(self.command("run").stdout, b'7/ab/ab/b!8/xyz/xyz/yz!')
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"\nrt_print_text:", asm)
        self.assertIn(b"\nrt_print_whole:", asm)

    def test_scalar_output_failure_retains_source_location(self):
        self.source("""
show(list(int) values) {
    print(values[0])
}
show([42])
""")
        self.command("build")
        binary = self.work / "main"
        expected = b"err at line 3: WriteFailed\n"
        with open("/dev/full", "wb") as sink:
            result = subprocess.run([binary], stdout=sink, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, expected))
        reader, writer = os.pipe()
        try:
            os.close(reader)
            result = subprocess.run([binary], stdout=writer, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, expected))
        finally:
            os.close(writer)

    def test_formatters_follow_value_types(self):
        for source, expected, real, wide in [
            ('x = 7\nprint(f"value={x}")', "value=7", False, False),
            ('name="Quicksand"\nprint(f"Hello {name}")', "Hello Quicksand", False, False),
            ('x = 12\nprint(str(x))', "12", False, False),
            ('x = [1,2]\nprint(str(x), f"value={x}")', "[1, 2] value=[1, 2]", False, False),
            ('x = {"a":1}\nprint(str(x), f"value={x}")', "{a: 1} value={a: 1}", False, False),
            ('x = {utf16("λ"):1}\nprint(str(x))', "{λ: 1}", False, True),
            ('x = {utf16("λ"):1.25}\nprint(str(x))', "{λ: 1.25}", True, True),
            ('x = {"a":[1.25]}\nprint(str(x))', "{a: [1.25]}", True, False),
            ('x = 1.25\nprint(f"value={x}")', "value=1.25", True, False),
            ('x = [1.25]\nprint(f"value={x}")', "value=[1.25]", True, False),
            ('x = [[utf16("猫")]]\nprint(str(x))', "[[猫]]", False, True),
        ]:
            with self.subTest(source=source):
                self.output('if true {\n' + source + '\n}', expected + "\n")
                listing = self.command("build", "--asm").stdout
                self.assertEqual(b"\nreal_text:" in listing, real)
                self.assertEqual(b"\nformat_wide:" in listing, wide)

    def test_known_output_agrees_with_dynamic_path(self):
        for source in [
            'x = 4\ny = x + 2\nprint(x * y, -x, x != y, x << 2, y >> 1)',
            'x = 2\nprint(floordiv(-7, x), 7 % x, (double) x < 4.5)',
            'wrap int x = 2147483647\nprint(x + 1, x * 2)',
            'uint64 n = 18446744073709551615\nprint(n >> 63, n, n > 0)',
            's = "a\\0é"\nt = utf16("🙂")\nprint(s.len(), t.len(), s, t)',
            'x = 1.25\nprint(f"value={x}, double={x * 2}")',
            'x = 0.0\nprint(x / x, x != x / x, 1.0 / x, -x)',
            'a = true\nprint(!a, f"saved={a}")',
            'i = 1\ni = i + 2\nprint(i)',
        ]:
            with self.subTest(source=source):
                self.source("if true {\n" + source + "\n}")
                expected = self.command("run", "--target=v1").stdout
                self.source(source)
                for profile in ("v1", "v3", "v4"):
                    target = "--target=" + profile
                    listing = self.command("build", "--asm", target).stdout
                    self.assertNotIn(b"\nmain:", listing)
                    self.assertNotIn(b"cpuid", listing)
                    self.assertNotIn(b"xgetbv", listing)
                    self.assertLess((self.work / "main").stat().st_size, len(expected) + 400)
                    self.assertEqual(self.command("run", target).stdout, expected)

    def test_direct_return_and_failures(self):
        self.source("main() { x = 9; return x * 31 }")
        self.command("run", status=23)
        self.assertNotIn(b"\nmain:", self.command("build", "--asm").stdout)
        for source, error in [
            ("x = 0\nprint(floordiv(17, x))", "DivisionByZero"),
            ("x = 2147483647\nprint(x + 1)", "IntegerOverflow"),
            ("x = 128\nprint((int8) x)", "CastOutOfRange"),
            ("x = -1\nprint(1 << x)", "InvalidShift"),
        ]:
            with self.subTest(source=source):
                self.source(source)
                result = self.command("run", status=1)
                self.assertEqual(result.stdout, b"")
                self.assertEqual(result.stderr, f"panic at line 2: {error}\n".encode())

    def test_direct_output_preserves_allocation_limits(self):
        self.source('main() heap(0) { name = "quicksand"; print(f"Hi {name}") }')
        self.assertEqual(self.command("run").stdout, b"Hi quicksand\n")
        result = self.command("run", "--proof-budget", "0", status=1)
        self.assertIn(b"OutOfMemory", result.stderr)
        self.assertEqual(result.stdout, b"")
        self.source('greet(str name) heap(0) { return f"Hi {name}" }\nprint(greet("quicksand"))')
        result = self.command("run", status=1)
        self.assertIn(b"OutOfMemory", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_buffer_boundaries_and_reverse_views(self):
        for width in (0, 1, 1019, 1020, 1021, 1022, 1023, 1024, 1025, 2047, 2048, 4097):
            with self.subTest(width=width):
                x = ("ab" * 2100)[:width]
                source = f"""
s = "{x}"
values = [s[:], "", s, "end"]
print(values, values[:], sep = "|", end = "!")
"""
                self.output(source, f"[{x}, , {x}, end]|[{x}, , {x}, end]!")

    def test_mixed_nested_formats(self):
        self.output("""
print([[1.25, 3.5], [-0.5]], [[true, false], [true]])
print({utf16("λ"): 2, utf16("β"): 3})
print({utf16("猫"): 1.25, utf16("☁"): -3.5})
print({"a": [1.0, 2.0], "b": [-0.5]})
print({1: utf16("❄"), 2: utf16("☀")})
""", """[[1.25, 3.5], [-0.5]] [[true, false], [true]]
{λ: 2, β: 3}
{猫: 1.25, ☁: -3.5}
{a: [1.0, 2.0], b: [-0.5]}
{1: ❄, 2: ☀}
""")

    def test_multi_page_table_and_unicode_flush_order(self):
        key = "abc" * 420
        first = "界" * 700
        last = "𝄞" * 250
        self.output(f"""
print({{"{key}": utf16("{first}"), "tail": utf16("{last}")}})
""", f"{{{key}: {first}, tail: {last}}}\n")

    def test_large_collection_writes_and_failure_location(self):
        self.source("""
a = [i for i in 0..9999]
print(a)
print("end")
""")
        self.command("build")
        binary = self.work / "main"
        data = subprocess.check_output([binary], timeout=10)
        self.assertEqual(data, (str(list(range(10000))) + "\nend\n").encode())
        expected = b"err at line 3: WriteFailed\n"
        with open("/dev/full", "wb") as sink:
            result = subprocess.run([binary], stdout=sink, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, expected))
        reader, writer = os.pipe()
        try:
            os.close(reader)
            result = subprocess.run([binary], stdout=writer, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (1, expected))
        finally:
            os.close(writer)

    def test_buffered_output_releases_thread_lock_on_failure(self):
        self.source("""
worker(int n) {
    a = [x + n for x in 0..900]
    match print(a) { err(_) => {} }
}
thread.scope { for n in 1..10 { thread.start(worker, n) } }
""")
        self.command("build")
        with open("/dev/full", "wb") as sink:
            result = subprocess.run(["./main"], cwd=self.work, stdout=sink, stderr=subprocess.PIPE, timeout=10)
            self.assertEqual((result.returncode, result.stderr), (0, b""))

    def test_unwind_needed_on_scoped_failure(self):
        self.source("""
worker() { panic("failed") }
thread.scope { thread.start(worker) }
""")
        assembly = self.command("build", "--asm").stdout
        self.assertIn(b"\ncleanup_entry:", assembly)
        failed = self.command("run", status=1)
        self.assertIn(b"Panicked", failed.stderr)
