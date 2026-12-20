import math
import os
import random
import struct
import subprocess

from support import CompilerCase, ROOT


def forest(count=256):
    lines = [f"step{i}(int x) {{ return x + {i} }}" for i in range(count)]
    lines.append("x = 0")
    lines.extend(f"x = step{i}(x)" for i in range(count))
    lines.append("print(x)")
    return "\n".join(lines)


class PipelineTests(CompilerCase):
    def test_default_workers_obey_affinity(self):
        self.source(forest(160))
        permitted = os.sched_getaffinity(0)
        try:
            for count in range(1, min(4, len(permitted)) + 1):
                os.sched_setaffinity(0, sorted(permitted)[-count:])
                report = self.command("build", "--no-cache", "--timings")
                self.assertIn(f"workers {count} ".encode(), report.stderr)
                if count == 1:
                    baseline = (self.work / "main").read_bytes()
                else:
                    self.assertEqual((self.work / "main").read_bytes(), baseline)
        finally:
            os.sched_setaffinity(0, permitted)

    def test_failure_after_stealing_uses_first_diagnostic(self):
        lines = [f"step{i}() {{ return {i} }}" for i in range(601)]
        for index in [5, 102, 159, 303, 472]:
            lines[index] = f"step{index}() {{ xs = [1]; ys = xs; ys.append(3); print(xs) }}"
        self.source("\n".join(lines))
        baseline = self.command("check", "-j1", status=1).stderr
        self.assertIn(b"moved", baseline)
        for jobs in [2, 3, 7, 9, 13, 4, 8]:
            self.assertEqual(self.command("check", f"-j{jobs}", status=1).stderr, baseline)

    def test_parallel_build_determinism(self):
        self.source(forest())
        outputs = []
        for jobs in [1, 2, 4, 8, 3, 1]:
            report = self.command("build", "--no-cache", "--timings", f"-j{jobs}")
            self.assertIn(b"instances 257", report.stderr)
            self.assertIn(b"encode/link", report.stderr)
            outputs.append((self.work / "main").read_bytes())
        self.assertTrue(all(data == outputs[0] for data in outputs))
        self.assertEqual(self.command("run", "-j", "4").stdout, b"32640\n")

    def test_parallel_check_diagnostic_order(self):
        self.source("\n".join(f"step{i}() {{ xs = [1]; ys = xs; ys.append(3); print(xs) }}" for i in range(128)))
        messages = [self.command("check", "--no-cache", f"-j{jobs}", status=1).stderr for jobs in [1, 8, 3, 4, 8]]
        self.assertIn(b"moved", messages[0])
        self.assertTrue(all(message == messages[0] for message in messages))

    def test_job_limits(self):
        self.source('print("ok")')
        for args in [("-j",), ("-j", "-1"), ("-j0",), ("-j257",), ("-j1", "-j2"), ("-j3a",)]:
            self.assertIn(b"worker count", self.command("check", *args, status=1).stderr)

    def test_direct_binaries(self):
        self.source('print("Hello, world!")')
        for level, budget in [("v1", 380), ("v2", 380), ("v3", 380)]:
            self.command("build", "--target", level)
            binary = (self.work / "main").read_bytes()
            self.assertLessEqual(len(binary), budget)
            for omitted in [b"StackOverflow", b"OutOfMemory", b"libc.so", b"ld-linux",
                            b"UnsupportedCpu", b"\x0f\xa2", b"\x0f\x01\xd0"]:
                self.assertNotIn(omitted, binary)
            self.assertEqual(subprocess.check_output([self.work / "main"]), b"Hello, world!\n")

    def test_handwritten_elf_comparison(self):
        self.source('print("Hello, world!")')
        self.command("build")
        binary = self.work / "main"
        assembly = ROOT / "tests/perf/hello.S"
        for checked in [False, True]:
            obj = self.work / "hello.o"
            reference = self.work / "hello"
            flags = ["--defsym", "CHECKED=1"] if checked else []
            subprocess.run(["as", "--64", *flags, "-o", obj, assembly], check=True, timeout=5)
            subprocess.run(["objcopy", "-O", "binary", "-j", ".text", obj, reference], check=True, timeout=5)
            reference.chmod(0o700)
            self.assertEqual(subprocess.check_output([reference], timeout=5), b"Hello, world!\n")
            if not checked:
                self.assertEqual(reference.stat().st_size, 158)
                continue
            self.assertLessEqual(binary.stat().st_size, reference.stat().st_size)
            with open("/dev/full", "wb") as full:
                for program in [reference, binary]:
                    result = subprocess.run([program], stdout=full, stderr=subprocess.PIPE, timeout=5)
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(result.stderr, b"err at line 1: WriteFailed\n")

    def test_constant_output_matches_dynamic(self):
        source = 'uint64 x = 18446744073709551615\nprint("雪", -7, true, x, sep="|", end="!")\nprint("a\\x00b")'
        self.source(source)
        static = self.command("run")
        self.source("if true {\n" + source + "\n}")
        dynamic = self.command("run")
        self.assertEqual(static.stdout, dynamic.stdout)
        self.assertEqual(static.stdout, "雪|-7|true|18446744073709551615!a\x00b\n".encode())

    def test_direct_output_short_writes_and_failure_location(self):
        self.source('\n\nprint("' + 'a' * 1000000 + '")')
        self.command("build")
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"a" * 1000000 + b"\n")
        read_fd, write_fd = os.pipe()
        os.close(read_fd)
        with os.fdopen(write_fd, "wb") as output:
            result = subprocess.run([self.work / "main"], stdout=output, stderr=subprocess.PIPE, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, b"err at line 3: WriteFailed\n")

    def test_constant_float_output_uses_no_runtime_formatter(self):
        source = 'print(-0.0, 3.25, 1.25e-11, 0.0 / 0.0, 1.0 / 0.0)'
        self.source(source)
        self.command("build")
        output = b"-0.0 3.25 1.25e-11 nan inf\n"
        image = (self.work / "main").read_bytes()
        self.assertIn(output, image)
        self.assertLess(len(image), 430)
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), output)

    def test_binary64_shortest_round_trip_boundaries(self):
        rng = random.Random(480515)
        values = [0.0, -0.0, math.ulp(0.0), float.fromhex("0x1.fffffffffffffp+1023")]
        for exponent in range(-1074, 1024, 13):
            x = math.ldexp(1.0, exponent)
            values.extend([x, math.nextafter(x, 0.0), math.nextafter(x, math.inf)])
        for _ in range(512):
            x = struct.unpack("d", rng.randbytes(8))[0]
            if math.isfinite(x):
                values.append(x)
        source = "\n".join(f"print({x!r})" for x in values)
        expected = "".join(f"{x!r}\n" for x in values)
        self.output(source, expected)
        self.output("show(double x) { print(x) }\n" + source.replace("print(", "show("), expected)

    def test_expanded_constants_do_not_duplicate_large_buffers(self):
        size = 32000
        self.source('let chunk = "' + "q" * size + '"\n' + 'print(chunk)\n' * 50)
        self.command("build")
        image = self.work / "main"
        self.assertLess(image.stat().st_size, size * 2)
        self.assertEqual(subprocess.check_output([image], timeout=5), (b"q" * size + b"\n") * 50)

    def test_vector_lexer_validates_last_chunk(self):
        for n in range(33):
            text = b" " * 2048 + b'print("' + b" " * n + b'")'
            self.output(text, " " * n + "\n")
            for bad in [b"\0", b"\xff", b"\r"]:
                self.reject(text[:-2] + bad + text[-2:], "error")
