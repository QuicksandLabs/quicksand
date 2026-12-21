import random

from support import CompilerCase


class StaticText(CompilerCase):
    def test_generated_label_does_not_link_text_helpers(self):
        self.output('''
version = 42
label = f"sensor-v{version}"
str expected = "sensor-v42"
ascii prefix = "sensor-"
ascii suffix = "v42"
print(label == expected, label.startswith(prefix), label.endswith(suffix))
''', "true true true\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_startup", b"rt_format", b"rt_compare_text", b"rt_affix"):
            self.assertNotIn(helper, listing)
        image = (self.work / "main").read_bytes()
        self.assertLess(len(image), 450)
        self.command("build")
        self.assertEqual(image, (self.work / "main").read_bytes())

    def test_raw_byte_checks_match_input_driven_runtime(self):
        checks = "print(a == b, a != b, a < b, a <= b, a > b, a >= b, a.startswith(b), a.endswith(b))"
        rng = random.Random(82190)
        pairs = [(b"", b""), (b"", b"x"), (b"x", b""), (b"ab", b"abc"),
                 (b"a\0\xff", b"\0\xff"), (b"\xfe", b"\xff")]
        for i in range(12):
            a = bytes(x if x not in (10, 13) else 0 for x in rng.randbytes(i))
            pairs.append((a, a if i % 3 == 0 else a[1:] if i % 3 == 1 else a[:2]))
        def literal(data):
            return '"' + ''.join(f'\\x{x:02x}' for x in data) + '"'
        for a, b in pairs:
            with self.subTest(a=a, b=b):
                expected = " ".join(str(x).lower() for x in
                                    (a == b, a != b, a < b, a <= b, a > b, a >= b,
                                     a.startswith(b), a.endswith(b))) + "\n"
                self.output(f"str a = {literal(a)}\nstr b = {literal(b)}\n{checks}", expected)
                self.source("a = read_line(stdin)\nb = read_line(stdin)\n" + checks)
                self.assertEqual(self.command("run", stdin=a + b"\n" + b + b"\n").stdout, expected.encode())

    def test_wide_order_uses_code_units_and_supports_affixes(self):
        comparisons = r'''
utf16 a = "\u{100}🐿\0z"
utf16 b = "\u{ff}"
utf16 ending = "\0z"
utf16 beginning = "\u{100}🐿"
utf16 empty = ""
print(a > b, a < b, a.startswith(beginning), a.endswith(ending), a.endswith(empty), b.startswith(a))
'''
        expected = "true false true true true false\n"
        self.output(comparisons, expected)
        self.output("if true {\n" + comparisons + "\n}", expected)
