import random

from support import CompilerCase


def encoded(value, step):
    if step < 0:
        value = value[::-1]
    raw = ("." * (abs(step) - 1)).join(value)
    text = '"' + raw.replace("\0", "\\0") + '"'
    return text if step == 1 else f"{text}[::{step}]"


class SearchTests(CompilerCase):
    def test_substrings_in_strided_views(self):
        rng = random.Random(96257)
        for trial in range(48):
            alphabet = "abc\0"[:1 + trial % 4]
            length = rng.randint(0, 260)
            text = "".join(rng.choices(alphabet, k=length))
            if trial % 3:
                start = rng.randint(0, length)
                needle = text[start:start + rng.randint(1, 100)] or "x"
            else:
                needle = "".join(rng.choices(alphabet, k=rng.randint(1, 80)))
            replacement = "".join(rng.choices(alphabet, k=rng.randint(0, 11)))
            stride = lambda: rng.choice([-2, -1, 1, 2])
            limit = rng.randint(-1, 15)
            with self.subTest(trial=trial):
                self.output(f"""
text = {encoded(text, stride())}
needle = {encoded(needle, stride())}
replacement = {encoded(replacement, stride())}
print(text.index(needle) ?? -1, text.count(needle), needle in text)
print(text.startswith(needle), text.endswith(needle), text < needle)
print(text.split(needle, {limit}).join("|"))
print(text.replace(needle, replacement))
""", f"{text.find(needle)} {text.count(needle)} {needle in text}\n".lower() +
                f"{text.startswith(needle)} {text.endswith(needle)} {text < needle}\n".lower() +
                "|".join(text.split(needle, limit)) + "\n" + text.replace(needle, replacement) + "\n")

    def test_whole_search_has_typed_byte_string_operands(self):
        self.source("""
scan() {
    text = read_line(stdin)
    needle = read_line(stdin)
    print(text.index(needle) ?? -1, text.count(needle), needle in text, needle not in text)
}
scan()
scan()
scan()
scan()
""")
        stdin = b"ababa\naba\nabc\nxy\nabc\n\n\nx\n"
        expected = b"0 1 true false\n-1 0 false true\n0 4 true false\n-1 0 false true\n"
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            listing = self.command("build", "--asm", "--no-cache", target).stdout
            for helper in (b"rt_find_whole", b"rt_count_whole", b"rt_contains_whole"):
                self.assertIn(helper, listing)
            if level < 4:
                self.assertEqual(self.command("run", target, stdin=stdin).stdout, expected)
            image = (self.work / "main").read_bytes()
            self.command("build", target, "-j4")
            self.assertEqual((self.work / "main").read_bytes(), image)

    def test_literal_byte_count_uses_whole_text_header(self):
        self.source("""
scan() {
    text = read_line(stdin)
    print(text.count("a"), text.count("b"))
}
scan()
scan()
scan()
""")
        stdin = b"abc" * 64 + b"\n\nababa\n"
        output = b"64 64\n0 0\n3 2\n"
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", "--no-cache", target).stdout
            self.assertIn(b"<rt_input_whole>", asm)
            self.assertNotIn(b"<rt_input>", asm)
            if level < 4:
                self.assertEqual(self.command("run", target, stdin=stdin).stdout, output)
        self.output("""
scan(int n) {
    text = "ababa"
    if n == 0 { text = "" }
    print(text.count("a"))
}
scan(1)
scan(0)
""", "3\n0\n")

    def test_large_periodic_miss(self):
        text = "ab" * 200000
        needle = "ab" * 5000 + "aab"
        self.output(f'x = "{text}"\ny = "{needle}"\nprint(x.count(y), x.index(y) ?? -1, y in x)', "0 -1 false\n")

    def test_empty_and_edge_matches(self):
        self.output(r'''print("".index(""), "".count(""), "" in "", "abc".count(""))
print("ababa".replace("aba", "x"), "aaaa".replace("aa", "").len())
print("".replace("abc", "x").len(), "".split("x").len())
print("ababa".split("aba").join("/"), "abab".split("ab").join("/"))
''', "0 1 true 4\nxba 0\n0 1\n/ba //\n")
        self.fails('print("x".replace("", "a"))', "EmptySeparator", "err")

    def test_validation_near_vector_tails(self):
        for length in [0, 15, 16, 31, 32, 33, 62, 63, 64, 65, 127]:
            with self.subTest(length=length):
                prefix = "a" * length
                self.output(f'print(utf8("{prefix}🧪").len())', f"{length + 4}\n")
                self.fails(f'print(utf8("{prefix}\\xf0\\x9f\\xa7"))', "InvalidEncoding", "err")
                self.fails(f'print(ascii("{prefix}🧪"))', "InvalidEncoding", "err")
