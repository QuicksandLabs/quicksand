import random
import struct
from support import CompilerCase


def literal(text):
    return '"' + "".join(f"\\x{x:02x}" for x in text.encode()) + '"'


def units(text):
    data = text.encode("utf-16-le")
    return struct.unpack(f"<{len(data) // 2}H", data)


def whitespace_cases():
    candidates = sorted({scalar + offset for scalar in
                         [9, 13, 28, 32, 0x85, 0xA0, 0x1680, 0x180E, 0x2000, 0x200A,
                          0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF, 0x10000, 0x1F600]
                         for offset in (-1, 0, 1)})
    spaces = "".join(chr(scalar) for scalar in range(0x3001) if chr(scalar).isspace())
    return ["", spaces, spaces + "𝔘\0你好 😀" + spaces[::-1]] + [
        spaces + chr(scalar) + spaces for scalar in candidates
    ]


def unicode_trim_case():
    source = ["""
narrow(utf8 text) { print(text.strip(), text.lstrip(), text.rstrip(), sep="|") }
wide(utf16 text) { print(text.strip(), text.lstrip(), text.rstrip(), sep="|") }
raw(str text) { print(text.strip(), text.lstrip(), text.rstrip(), sep="|") }
ascii ascii_text = "\\x1e hello \\x1f"
print(ascii_text.strip(), ascii_text.lstrip(), ascii_text.rstrip(), sep="|")
"""]
    ascii_text = b"\x1e hello \x1f"
    want = [b"|".join([ascii_text.strip(), ascii_text.lstrip(), ascii_text.rstrip()]) + b"\n"]
    raw = "\x1f  word  \x1c\u00a0\x20"
    source.append(f"raw({literal(raw)})")
    buffer = raw.encode()
    want.append(b"|".join([buffer.strip(), buffer.lstrip(), buffer.rstrip()]) + b"\n")
    for case in whitespace_cases():
        result = "|".join([case.strip(), case.lstrip(), case.rstrip()]).encode() + b"\n"
        for method in ("narrow", "wide"):
            source.append(f"{method}({literal(case)})")
            want.append(result)
    return "\n".join(source), b"".join(want)


class Utf16Tests(CompilerCase):
    def test_default_unicode_whitespace(self):
        source, expected = unicode_trim_case()
        self.output(source, expected.decode())

    def test_unicode_lines_boundaries(self):
        breaks = ["\n", "\r", "\r\n", "\v", "\f", "\x1c", "\x1d", "\x1e", "\x85", "\u2028", "\u2029"]
        neighbors = "\t\x1b\x1f\x84\x86\u00a0\u2008\u2027\u202a\0"
        cases = ["", neighbors, "😀𐀀", "".join(breaks), "λ\r\x85中\r\n😀\r\r\n",
                 "🐻" + neighbors + "𝔘\u2028", "x\r\u2028\n", "a\r\r", "c\u2029\r"]
        cases.extend(part for separator in breaks for part in
                     (separator, separator + "α" + separator, "a" + separator + separator + "b"))
        cases.extend("x" * offset + separator + "z" * 19 + "😀" for offset in
                     (7, 8, 9, 15, 16, 17, 31, 32, 33) for separator in ("", "\r\n", "\u2028"))
        source = ["""
narrow(utf8 text) { print(text.lines().len(), text.lines().join("|")) }
wide(utf16 text) { print(text.lines().len(), text.lines().join("|")) }
view8(utf8 text) { narrow(text[1:]) }
view16(utf16 text) { wide(text[1:]) }
raw(str text) { print(text.lines().len(), text.lines().join("|")) }
ascii ascii_text = "a\\x0b\\x0c\\x1c\\r\\nb"
print(ascii_text.lines().len(), ascii_text.lines().join("|"))
raw("xa\\nbx"[1:-1])
raw("a\\xc2\\x85b\\xe2\\x80\\xa8c\\nd")
"""]
        want = ["2 a\v\f\x1c|b\n", "2 a|b\n", "2 a\x85b\u2028c|d\n"]
        for offset in (1, 15, 16, 17, 31, 32, 33):
            text = "x" * offset + "\r\n" + "z" * 19 + "\u0085"
            source.append(f"raw({literal(text)})")
            want.append("2 " + text.replace("\r\n", "|") + "\n")
        for text in cases:
            parts = text.splitlines()
            line = f"{len(parts)} " + "|".join(parts) + "\n"
            for kind in ("narrow", "wide"):
                source.append(f"{kind}({literal(text)})")
                want.append(line)
            if len(text) > 16:
                for kind in ("view8", "view16"):
                    source.append(f"{kind}({literal('a' + text)})")
                    want.append(line)
        source = "\n".join(source)
        self.output(source, "".join(want))
        self.source(source)
        self.command("build", "--no-cache", "-j1")
        cold = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), cold)

    def test_unicode_lines_ownership_and_failure(self):
        self.output("""
mut growable(utf8) text = "a\u0085b\u2028c"
let parts = [copy(part) for part in text.lines()]
text[0] = 'X'
text += "!"
print(parts.join("|"), text)
""", "a|b|c X\x85b\u2028c!\n")
        self.reject('utf8 text = "a"\nprint(text.lines("|"))', "expected no arguments")
        self.fails("""
check(utf16 text) heap(0) { print(text.lines().len()) }
check("a\u2028b")
""", "OutOfMemory", "err")

    def test_literal_and_dynamic_length_and_units(self):
        value = "Aé日🧪\0"
        code = units(value)
        self.output(f"""
let utf16 fixed = {literal(value)}
mut utf16 runtime = {literal(value)}
print(fixed, runtime, fixed.len(), runtime.len(), fixed[-1], runtime[-2])
for x in fixed {{ print(x) }}
for x in runtime {{ print(x) }}
""", f"{value} {value} 6 6 0 {code[-2]}\n" + "".join(f"{x}\n" for x in code) * 2)
        self.output(r'print(utf16("a\0b"), utf16("\u{1f600}").len())', "a\0b 2\n")

    def test_context_and_static_output(self):
        self.output("""
utf16 answer = "a" + "b" + "🧪"
utf16 many = "λ" * 3
utf16 first(utf16 x) { return "😀" if true else x }
print(answer, many, first("x"))
""", "ab🧪 λλλ 😀\n")
        self.source('print(utf16("Hello, world!"))')
        self.command("build")
        compiled = (self.work / "main").read_bytes()
        self.assertLessEqual(len(compiled), 380)
        self.source('print("Hello, world!")')
        self.command("build")
        self.assertEqual(compiled, (self.work / "main").read_bytes())

    def test_explicit_conversion_and_contiguous_slice(self):
        self.output("""
raw = "aé日🧪"
wide = utf16(raw)
print(raw.len(), wide.len(), utf8(wide), str(wide), utf16(wide))
v = "a0b1c2"
print(utf16(v[1:5]), ascii(utf16(v[2:4])))
""", "10 5 aé日🧪 aé日🧪 aé日🧪\n0b1c b1\n")
        self.fails('utf16 x = "helloλ"\nprint(ascii(x))', "InvalidEncoding", "err")
        self.reject('utf16 x = "a"\nstr y = x', "cannot convert")
        self.reject('s = "x"\nutf16 x = s', "cannot convert")
        self.reject('utf16 x = "a"\nraw = "a"\nprint(x + raw)', "incompatible")
        self.reject('utf16 x = "a"\nraw = "a"\nprint(raw in x)', "explicit conversion")
        self.reject('utf16 x = "a"\nprint(f"x={x}")', "explicit conversion")
        self.reject('utf16 x = utf16(read_line(stdin))', "tainted")

    def test_reject_malformed_utf8(self):
        for raw in [r"\xff", r"\xf0", r"\xed\xa0\x80", r"\xf0\x80\x80\x80", r"\xe0\x80\xbf", r"\xf4\x90\x80\x80"]:
            with self.subTest(raw=raw):
                self.reject(f'utf16 text = "{raw}"', "not valid utf16")
                self.fails(f'print(utf16("{raw}"))', "InvalidEncoding", "err")
                self.fails(f'raw = "{raw}"\nprint(utf16(raw))', "InvalidEncoding", "err")

    def test_slice_boundaries(self):
        self.output("""
utf16 t = "a😀b"
print(t[1:-1], t[1:3], t[-3:])
match t[0:2] { err(e) => print(e) }
match t[2:] { err(e) => print(e) }
match t[2:2] { err(e) => print(e) }
print(t, t[:].len())
""", "😀 😀 😀b\nInvalidEncoding\nInvalidEncoding\nInvalidEncoding\na😀b 4\n")
        for step in ["2", "-1", "i"]:
            self.reject(f'utf16 t = "a"\ni = 1\nprint(t[::{step}])', "slice steps are not supported")
        self.fails('utf16 s = "x"\nprint(s[1])', "OutOfBounds")

    def test_surrogate_edits_and_aliases(self):
        self.output("""
edit(mutable(utf16) w, int i, uint16 value) {
    w[i] = value
    return w
}
growable(utf16) text = "A😀"
saved = copy(text)
text[0]++
text[-1] = 56831
part = copy(text[-2:])
part[1]++
print(text, saved, part)
match edit(text, 0, 55296) { err(e) => print(e, text) }
match edit(text, 1, 57343) { err(e) => print(e, text) }
match edit(text, 2, 55296) { err(e) => print(e, text) }
text += text
text *= 2
print(text, text.len(), saved)
""", "B🗿 A😀 😀\n" + "InvalidEncoding B🗿\n" * 3 + "B🗿" * 4 + " 12 A😀\n")

    def test_growth_uses_units_and_preserves_ownership(self):
        self.output("""
collect(int n) heap(400KiB) {
    growable(utf16) text = ""
    for i in 1..n { text += "😀" }
    print(text.len(), text[-2:], text[1], text.count("😀"))
}
collect(90000)
""", "180000 😀 56832 90000\n")

    def test_methods_do_not_match_between_code_units(self):
        for qualifier in ["", "let "]:
            self.output(qualifier + r"""
utf16 text = "ĀĀλ😀λ"
print("ā" in text, text.count("\u{1}"), text.index("\u{1}") ?? -1)
print("λ" in text, "a" not in text, text.count("λ"), text.index("😀"), text.startswith("Ā"), text.endswith("λ"))
print(text.count(""), text.index(""), text.replace("λ","a"), text.split("λ").join("/"))
""", "false 0 -1\ntrue true 2 3 true true\n7 0 ĀĀa😀a ĀĀ/😀/\n")

    def test_lists_and_lines(self):
        self.output(r"""
list(utf16) words = ["😀", "B", "λ", "Ā", "ÿ"]
words.sort()
print(words, words.min(), words.max(), words.join("⚡"))
print(str(words), f"{words}")
utf16 text = " \tA\r\n😀\nB\r\n"
print(text.strip().lines(), text.lstrip().len(), text.rstrip().len())
""", "[B, ÿ, Ā, λ, 😀] B 😀 B⚡ÿ⚡Ā⚡λ⚡😀\n[B, ÿ, Ā, λ, 😀] [B, ÿ, Ā, λ, 😀]\n[A, 😀, B] 9 9\n")

    def test_transcoding_with_random_scalars(self):
        rng = random.Random(8821)
        points = [0, 1, 127, 128, 2047, 2048, 0xd7ff, 0xe000, 0xffff, 0x10000, 0x10ffff]
        points.extend(rng.randrange(0x110000) for _ in range(5000))
        text = "".join(chr(x) for x in points if x not in (10, 13) and not 0xd800 <= x <= 0xdfff)
        self.source("""
raw = read_line(stdin)
text = utf16(raw)
print(text.len(), utf8(text).len(), str(text) == raw)
print(text)
for word in text { print(word) }
""")
        raw = text.encode()
        output = self.command("run", stdin=raw + b"\n").stdout
        encoded = units(text)
        self.assertEqual(output, f"{len(encoded)} {len(raw)} true\n".encode() + raw + b"\n" +
                         "".join(f"{x}\n" for x in encoded).encode())

    def test_cache_keys_cover_the_full_utf16_literal(self):
        for final in "αβΩα":
            self.source('value() { utf16 s = "123456789' + final + '"\nreturn s }\nprint(value())')
            cached = self.command("run").stdout
            self.assertEqual(cached, ("123456789" + final + "\n").encode())
            self.assertEqual(cached, self.command("run", "--no-cache").stdout)

    def test_constant_and_dynamic_search(self):
        rng = random.Random(6166)
        for i in range(40):
            alphabet = "ab\u0100🧪λ\0\ufffe"[:1 + i % 7]
            subject = "".join(rng.choices(alphabet, k=rng.randrange(220)))
            if i % 3:
                start = rng.randrange(len(subject) + 1)
                pattern = subject[start:start + rng.randint(1, 85)] or "λ"
            else:
                pattern = "".join(rng.choices(alphabet, k=rng.randint(1, 60)))
            limit = rng.randint(-1, 8)
            at = subject.find(pattern)
            position = -1 if at < 0 else len(units(subject[:at]))
            result = f"{position} {subject.count(pattern)} {pattern in subject} {units(subject) < units(pattern)}\n"
            self.output(f"""
let utf16 a = {literal(subject)}
let utf16 b = {literal(pattern)}
mut utf16 x = a
mut utf16 y = b
print(a.index(b) ?? -1, a.count(b), b in a, a < b)
print(x.index(y) ?? -1, x.count(y), y in x, x < y)
print(x.replace(y, "🧪"))
print(x.split(y, {limit}).join("/"))
""", result.lower() * 2 + subject.replace(pattern, "🧪") + "\n" + "/".join(subject.split(pattern, limit)) + "\n")
