import random

from support import CompilerCase


class CountBounds(CompilerCase):
    def test_all_lengths_including_empty_and_strided(self):
        self.source(r"""
int count_lines(str text) {
    int n = 0
    for c in text {
        if c == '\n' { n += 1 }
    }
    return n
}
int occurrences(list(int) values, int needle) {
    total = 0
    for x in values {
        if x != needle { continue }
        total += 1
    }
    return total
}
xs = [1, 2, 1, 3, 1, 4]
print(count_lines(""), count_lines("\n\n"), count_lines("x\nf\nz\nxx"[1:-1]))
print(occurrences(xs, 1), occurrences(xs[:], 1), occurrences(xs[:], 1))
""")
        listing = self.command("lower").stdout
        self.assertIn(b"int count_lines(str text)", listing)
        self.assertIn(b"int count_lines(str_view text)", listing)
        self.assertEqual(listing.count(b"proved IntegerOverflow"), 3)
        self.assertNotIn(b"check IntegerOverflow", listing)
        self.assertEqual(self.command("run").stdout, b'0 2 3\n3 3 3\n')
        self.assertIn(b"undeclared outcome", self.command("check", "--proof-budget", "0", status=1).stderr)

    def test_updated_caller_bounds_invalidate_the_proof(self):
        for initial, sign in [(2147483646, "+"), (-2147483647, "-")]:
            definition = f"""count(str s) {{
    n = {initial}
    for c in s {{ if c == 'a' {{ n {sign}= 1 }} }}
    return n
}}
"""
            for length in (1, 2, 0, 3, 1):
                self.source(definition + f'print(count("{"a" * length}"))')
                if length > 1:
                    self.assertIn(b"check IntegerOverflow", self.command("lower").stdout)
                    for args in ((), ("--no-cache",), ("--proof-budget", "0")):
                        self.assertIn(b"IntegerOverflow", self.command("run", *args, status=1).stderr)
                else:
                    self.assertIn(b"proved IntegerOverflow", self.command("lower").stdout)
                    n = initial + (length if sign == "+" else -length)
                    self.assertEqual(self.command("run").stdout, f"{n}\n".encode())

    def test_do_not_discharge_unsafe_updates(self):
        for body in (
            "n += 1; n += 1",
            "for d in text { n += 2 }",
            "if c == 'x' { n = 2147483647 }; n += 1",
            "while n < 2147483647 { n += 1 }; n += 1",
            "if c == 'x' { n += 2 }",
        ):
            with self.subTest(body=body):
                self.source(f"""count(str text) {{
    n = 2147483646
    for c in text {{ {body} }}
    return n
}}
print(count("x"))
""")
                self.assertIn(b"check IntegerOverflow", self.command("lower").stdout)
                self.assertIn(b"IntegerOverflow", self.command("run", status=1).stderr)

    def test_small_width_boundaries(self):
        for ty, first, step, last in [("int8", 121, 2, 127), ("int16", -32762, -2, -32768),
                                      ("uint8", 246, 3, 255), ("uint16", 15, -5, 0)]:
            for count in (3, 4):
                with self.subTest(ty=ty, count=count):
                    update = ("+=" if step >= 0 else "-=") + str(abs(step))
                    self.source(f"""tally(str text) {{
    {ty} n = {first}
    for c in text {{ if c == 'x' {{ n {update} }} }}
    return n
}}
print(tally("{"x" * count}"))
""")
                    if count == 4:
                        self.assertIn(b"IntegerOverflow", self.command("run", status=1).stderr)
                    else:
                        self.assertEqual(self.command("run").stdout, f"{last}\n".encode())

    def test_random_boundary_differential(self):
        rng = random.Random(493)
        lines, expected = [], []
        for j in range(96):
            text = "".join(rng.choice("ab") for _ in range(rng.randrange(16)))
            step = rng.randrange(1, 5)
            initial = 2147483647 - rng.randrange(20)
            if j & 1:
                initial = -1 - initial
                step = -step
            update = ("+=" if step >= 0 else "-=") + str(abs(step))
            result = initial + text.count("a") * step
            lines.append(f"""test{j}(str text) {{
    n = {initial}
    for c in text {{ if c == 'a' {{ n {update} }} }}
    return n
}}
match test{j}("{text}") {{ ok(value) => print(value); panic(reason) => print(reason) }}""")
            expected.append(str(result) if -(1 << 31) <= result < (1 << 31) else "IntegerOverflow")
        self.source("\n".join(lines))
        for args in [(), ("--proof-budget", "0"), ("--no-cache", "-j4")]:
            self.assertEqual(self.command("run", *args).stdout.decode().splitlines(), expected)


class ByteCount(CompilerCase):
    def test_every_tail_strided_repeated_and_embedded_zero(self):
        self.source(r"""
tally(str text, str needle) {
    print(text.count("\n"), text.count("\0"), text.count("\xff"), text.count(needle))
}
text = "a\n\0\xff\nxy" * 37
for n in 0..text.len() {
    part = text[:n]
    tally(part, "\n")
    tally(part[1:], "\xff")
    tally(part[:-1], "\0")
    tally(part[2:5], "\n")
}
""")
        text = b"a\n\x00\xff\nxy" * 37
        expected = []
        for n in range(len(text) + 1):
            part = text[:n]
            for view, needle in ((part, 10), (part[1:], 255), (part[:-1], 0), (part[2:5], 10)):
                expected.append(" ".join(str(view.count(value)) for value in (10, 0, 255, needle)))
        for flags in ((), ("--target=v1",), ("--target=v2",), ("--target=v3",), ("--proof-budget", "0")):
            with self.subTest(flags=flags):
                result = self.command("run", *flags)
                self.assertEqual(result.stdout.decode().splitlines(), expected)

    def test_byte_counts_across_vector_boundaries(self):
        self.source(r"""
report(str s, str needle) {
    print(s.count("x"), s.count(needle), s.count("xx"), s.count(""))
}
for n in [0,1,15,16,17,31,32,33,63,64,65,127,128,129,8159,8160,8161,8192,65536,1048577] {
    report("x" * n, "x")
}
""")
        lengths = [0, 1, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 8159, 8160, 8161, 8192, 65536, 1048577]
        expected = [f"{n} {n} {n // 2} {n + 1}" for n in lengths]
        for flag in ("--target=v3", "--target=v1", "--no-cache"):
            self.assertEqual(self.command("run", flag).stdout.decode().splitlines(), expected)

    def test_uses_only_avx2_for_wide_literal_count(self):
        self.source('count_lines(str s) { return s.count("a") }\nprint(count_lines("a" * 257))')
        for flags in ((), ("--target=v3",), ("--target=v4",)):
            code = self.command("build", "--asm", *flags).stdout.split(b"count_lines:\n")[1].split(b"\n_start:")[0]
            self.assertIn(b"vpcmpeqb", code)
            self.assertIn(b"vpsadbw", code)
            self.assertNotIn(b"popcnt", code)
            self.assertNotIn(b"rt_count", code)
            self.assertNotIn(b"rt_text", code)
        code = self.command("build", "--target=v1", "--asm").stdout
        self.assertNotIn(b"vpcmpeqb", code)
        self.assertNotIn(b"cpuid", code)
        self.assertEqual(self.command("run", "--target=v1").stdout, b"257\n")

    def test_repeated_caller_edits_preserve_bytes_and_length_proofs(self):
        for text in ("a" * 63, "a" * 64, "b", "abc" * 32, ""):
            self.source(f'int hits(str text) {{ return text.count("a") }}\nprint(hits("{text}"))')
            self.command("build", "--target=v3")
            data = (self.work / "main").read_bytes()
            self.assertEqual(b"UnsupportedCpu" in data, len(text) >= 64)
            self.command("build", "--no-cache", "--target=v3", "-o", "clean")
            self.assertEqual((self.work / "clean").read_bytes(), data)
            self.assertEqual(self.command("run").stdout, f"{text.count('a')}\n".encode())

    def test_preserves_live_vectors(self):
        self.source(r"""
score(str s, float8 values) {
    a = values * 2.0
    n = s.count("a")
    b = values + a
    print(n, a.sum(), b.sum())
}
score("ab" * 500, float8(1,2,3,4,5,6,7,8))
""")
        for flags in ((), ("--target=v1",), ("--target=v3",)):
            self.assertEqual(self.command("run", *flags).stdout, b"500 72.0 108.0\n")

    def test_constant_needle_proves_return_range_and_multi_byte_overlap(self):
        self.source(r"""
int missing(str s) { return s.len() - s.count("x") }
show(str s, str key) { print(missing(s), s.count(key), s.count("aa")) }
show("aaaaa", "aaa")
show("xxxx", "")
""")
        self.assertEqual(self.command("run").stdout, b"5 1 2\n0 5 0\n")

    def test_byte_count_does_not_accept_other_argument_forms(self):
        for arg in ["1", "true", "x=\"a\"", "\"a\", \"b\"", ""]:
            with self.subTest(arg=arg):
                self.source(f'count(str text) {{ return text.count({arg}) }}\nprint(count("a"))')
                self.command("check", status=1)
