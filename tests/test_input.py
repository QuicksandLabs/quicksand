import os
import random
import subprocess

from support import CompilerCase


class LineInput(CompilerCase):
    def records(self, limit, data):
        self.source(f"""
while true {{
    match read_line(stdin, max={limit}) {{
        ok(line) => print(line.len(), line)
        err(TooLong _) => print("long")
        none => break
    }}
}}
""")
        records = data.replace(b"\r\n", b"\n").split(b"\n")
        if not records[-1]:
            records.pop()
        expected = b"".join(
            str(len(line)).encode() + b" " + line + b"\n" if len(line) <= limit else b"long\n"
            for line in records
        )
        result = self.command("run", stdin=data)
        self.assertEqual(result.stdout, expected)

    def test_crlf_and_cap_at_buffer_boundaries(self):
        for limit in [0, 1, 15, 16, 17, 4094, 4095, 4096, 8192]:
            with self.subTest(limit=limit):
                self.records(limit, b"a" * 4095 + b"\r\nb\n" + b"x" * limit + b"\r\n" +
                             b"c" * limit + b"\r\r\n\n" + b"d" * (limit + 1) + b"\nend\r")

    def test_arbitrary_binary_lines_and_oversized_recovery(self):
        rng = random.Random(79429)
        binary = bytearray()
        for length in [1, 4095, 4096, 4097, 65535, 1, 3, 0, 17, 33, 128, 160000]:
            line = rng.randbytes(length).replace(b"\n", b"\x00")
            binary.extend(line)
            binary.extend(rng.choice([b"\r\n", b"\r\r\n", b"\n"]))
        binary.extend(b"ok\nlast")
        for limit in [32, 4096, 65535, 200000]:
            with self.subTest(limit=limit):
                self.records(limit, bytes(binary))

    def test_short_reads_without_a_terminator_do_not_delay_cap_failure(self):
        self.source('match read_line(stdin, max=2) { err(TooLong _) => print("rejected") }')
        self.command("build")
        with subprocess.Popen([self.work / "main"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as child:
            try:
                child.stdin.write(b"abc")
                child.stdin.flush()
                self.assertEqual(child.wait(timeout=4), 0)
                self.assertEqual(child.stdout.read(), b"rejected\n")
                self.assertEqual(child.stderr.read(), b"")
            finally:
                if child.poll() is None:
                    child.kill()

    def test_quota_failure_discards_only_the_failed_record(self):
        self.source("""
small() heap(16) { return read_line(stdin) }
match small() { err(OutOfMemory _) => print("rejected") }
print(read_line(stdin))
""")
        for length in [8, 17, 4094, 4095, 4096, 4097, 65535]:
            with self.subTest(length=length):
                result = self.command("run", stdin=b"x" * length + b"\r\nnext\n")
                self.assertEqual(result.stdout, b"rejected\nnext\n")
        self.source('read() heap(0) { return read_line(stdin, max=0) }\nprint(read())')
        self.assertEqual(self.command("run", stdin=b"\r\n").stdout, b"\n")

    def test_real_input_errors_and_plain_sse2_requirements(self):
        self.source('match read_line(stdin) { err(ReadFailed _) => print("failed") }')
        self.command("build")
        binary = self.work / "main"
        self.assertNotIn(b"UnsupportedCpu", binary.read_bytes())
        fd = os.open(self.work, os.O_RDONLY | os.O_DIRECTORY)
        try:
            result = subprocess.run([binary], stdin=fd, capture_output=True, timeout=5)
        finally:
            os.close(fd)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"failed\n", b""))

    def test_override_result_obeys_byte_cap_and_taint(self):
        (self.work / "source.q").write_text('read_line(int max = 5) { return "éé" }')
        self.output("""
#import "source.q" as memory
read() {
    let max = 2 + 1
    apply (io = memory) { return read_line(stdin, max=max) }
}
exact() { apply (io = memory) { return read_line(stdin, max=4) } }
match read() { err(TooLong _) => print("long") }
print(exact())
""", "long\néé\n")
        self.reject("""
#import "source.q" as memory
apply (io = memory) { str trusted = read_line(stdin, max = 4) }
""", "tainted")
