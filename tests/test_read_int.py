import os
import random
import re
import subprocess

from support import CompilerCase


class IntegerInput(CompilerCase):
    def test_heap_zero_and_shared_input_buffer(self):
        self.source("""
integer() heap(0, static) { return int8.read_int(stdin, max=4) }
print(integer(), read_line(stdin), uint64.read_int(stdin))
""")
        result = self.command("run", stdin=b"-128\r\nlabel\n18446744073709551615")
        self.assertEqual(result.stdout, b"-128 label 18446744073709551615\n")

    def test_general_runtime_returns_typed_integer_results(self):
        self.source("""
show(list(int) xs) {
    n = int8.read_int(stdin, max=4)
    text = read_line(stdin)
    r = int.parse(text[::-1])
    print(xs[0] + n, r, n < 0)
}
show([7])
""")
        data = b"-12\r\n321\n"
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                report = self.command("stack", target).stdout
                frame = re.search(rb"show: frame (\d+) bytes", report)
                self.assertIsNotNone(frame)
                self.assertLessEqual(int(frame[1]), 480)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                for helper in (b"rt_input_int", b"rt_parse_int"):
                    self.assertRegex(listing, rb"<" + helper + rb">\n[^\n]+test edx, edx")
                if level <= 3:
                    self.assertEqual(self.command("run", target, stdin=data).stdout, b"-5 123 true\n")
                first = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), first)

    def test_boundaries_and_recovery(self):
        self.source("""
while true {
    match uint8.read_int(stdin, max=3) {
        ok(n) => print(n)
        err(InvalidInteger _) => print("invalid")
        err(TooLong _) => print("long")
        none => break
    }
}
""")
        result = self.command("run", stdin=b"255\r\n256\n-0\n+7\n\r\n+\n0\0\nZ123\n18\r\r\n9")
        self.assertEqual(result.stdout, b"255\ninvalid\ninvalid\n7\ninvalid\ninvalid\ninvalid\nlong\ninvalid\n9\n")

    def test_limit_recovery_alternates_typed_and_materialized_reads(self):
        self.source("""
match uint8.read_int(stdin, max=3) {
    err(TooLong _) => print("long")
    ok(n) => print(n)
    none => print("premature EOF")
}
print(read_line(stdin))
print(uint64.read_int(stdin))
match read_int(stdin) {
    none => print("none")
    ok(n) => print(n)
}
""")
        for length in (4094, 4095, 4096, 8191):
            with self.subTest(length=length):
                data = b"Z" + b"0" * (length - 1) + b"\r\nlabel\n42"
                result = self.command("run", "--target=v1", stdin=data)
                self.assertEqual((result.stdout, result.stderr), (b"long\nlabel\n42\nnone\n", b""))

    def test_all_integer_widths_and_split_crlf(self):
        self.source("""
print(int8.read_int(stdin), int16.read_int(stdin), int32.read_int(stdin), int64.read_int(stdin))
print(uint8.read_int(stdin), uint16.read_int(stdin), uint32.read_int(stdin), uint64.read_int(stdin))
""")
        first = b"0" * 4091 + b"127\r\n"
        rest = b"-32768\n-2147483648\n-9223372036854775808\n255\n65535\n4294967295\n18446744073709551615\n"
        out = self.command("run", stdin=first + rest).stdout
        self.assertEqual(out, b"127 -32768 -2147483648 -9223372036854775808\n"
                              b"255 65535 4294967295 18446744073709551615\n")

    def test_matches_materialized_parser_on_records(self):
        rng = random.Random(494572)
        records = [b"", b"+", b"-", b"0", b"-0", b"-2147483649", b"2147483647", b"2147483648",
                   b"\xff", b"0" * 4095 + b"2", b"12\r", b"\0"]
        for _ in range(128):
            if rng.randrange(2):
                records.append(str(rng.randrange(-(1 << 32), 1 << 32)).encode())
            else:
                records.append(rng.randbytes(rng.randrange(12)).replace(b"\n", b"\0"))
        stdin = b"\r\n".join(records) + b"\r\n"
        program = """
while true {
    line = read_line(stdin) ?? break
    match int.parse(line) {
        ok(n) => print(n)
        err(InvalidInteger _) => print("invalid")
    }
}
"""
        self.source(program)
        expected = self.command("run", stdin=stdin).stdout
        self.source("""
while true {
    match read_int(stdin) {
        ok(n) => print(n)
        err(InvalidInteger _) => print("invalid")
        none => break
    }
}
""")
        self.assertEqual(self.command("run", stdin=stdin).stdout, expected)

    def test_read_failure_and_rejections(self):
        self.source('match read_int(stdin) { err(ReadFailed _) => print("failed") }')
        self.command("build", "--target=v1")
        fd = os.open(self.work, os.O_RDONLY | os.O_DIRECTORY)
        try:
            result = subprocess.run([self.work / "main"], stdin=fd, capture_output=True, timeout=5)
        finally:
            os.close(fd)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"failed\n", b""))
        (self.work / "main").unlink()
        self.reject("print(read_int(stdin, max=1048577))", "1048576")
        self.reject("print(read_int(stdout))", "requires stdin")
        self.source("print(read_int(stdin))")
        result = self.command("build", "--target=aarch64", status=1)
        self.assertIn(b"read_int", result.stderr)

    def test_compact_paths_have_no_general_startup(self):
        self.source("print(read_int(stdin), int64.read_int(stdin), uint8.read_int(stdin))")
        self.assertEqual(self.command("run", stdin=b"7\r\n-9223372036854775808\n255").stdout,
                         b"7 -9223372036854775808 255\n")
        listing = self.command("build", "--target=v1", "--asm", "--no-cache").stdout
        self.assertIn(b"rt_scalar_read_integer:", listing)
        self.assertNotIn(b"rt_startup:", listing)
        image = (self.work / "main").read_bytes()
        self.assertLess(len(image), 3500)
        self.command("build", "--target=v1")
        self.assertEqual(image, (self.work / "main").read_bytes())
        self.source('print(read_int(stdin), read_line(stdin))')
        listing = self.command("build", "--target=v1", "--asm", "--no-cache").stdout
        self.assertNotIn(b"rt_scalar_read_integer:", listing)
        self.assertIn(b"rt_startup:", listing)
        self.assertEqual(self.command("run", stdin=b"3\nok\n").stdout, b"3 ok\n")

    def test_compact_reports_the_same_reason_kinds(self):
        self.source("\nprint(read_int(stdin, max=2))")
        for data, error in [(b"x\n", b"err at line 2: InvalidInteger\n"),
                            (b"123\n", b"err at line 2: TooLong\n"),
                            (b"", b"none at line 2\n")]:
            with self.subTest(data=data):
                result = self.command("run", stdin=data, status=1)
                self.assertEqual((result.stdout, result.stderr), (b"", error))

    def test_custom_provider_is_not_silently_bypassed(self):
        (self.work / "source.q").write_text('read_line(int max = 5) { return "4" }')
        self.reject("""
#import "source.q" as memory
load() { apply (io = memory) { return read_int(stdin) } }
print(load())
""", "read_int with a custom io provider")
