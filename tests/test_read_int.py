import os
import random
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

    def test_custom_provider_is_not_silently_bypassed(self):
        (self.work / "source.q").write_text('read_line(int max = 5) { return "4" }')
        self.reject("""
#import "source.q" as memory
load() { apply (io = memory) { return read_int(stdin) } }
print(load())
""", "read_int with a custom io provider")
