import itertools
import random

import test_utf16
from test_native_cross import CrossCase, TARGETS
from test_search import encoded
from test_utf16 import literal, units


def bytes_literal(data):
    return '"' + "".join(f"\\x{x:02x}" for x in data) + '"'


def report(text, pattern, wide=False):
    position = text.find(pattern)
    counted = text.count(pattern) if pattern or not wide else len(units(text)) + 1
    if wide and position != -1:
        position = len(units(text[:position]))
    x, y = (units(text), units(pattern)) if wide else (text, pattern)
    row = [position, counted, pattern in text, pattern not in text, text.startswith(pattern),
           text.endswith(pattern), x == y, x != y, x < y, x > y, x <= y, x >= y]
    return " ".join(str(v).lower() for v in row) + "\n"


def checker(kind):
    return f"""
check({kind} x, {kind} y) {{
    print(x.index(y) ?? -1, x.count(y), y in x, y not in x, x.startswith(y), x.endswith(y),
          x == y, x != y, x < y, x > y, x <= y, x >= y)
}}
"""


class CrossText(CrossCase):
    test_literal_and_dynamic_length_and_units = test_utf16.Utf16Tests.test_literal_and_dynamic_length_and_units

    def test_static_text_view_results_across_call_frames(self):
        self.output("""
noinline suffix(int n) { return "abcdef"[n:] }
noinline forward(int n) { return suffix(n) }
noinline choose(int n,bool b) { if b {return "abc"[n:]}; return "uvwxyz"[n:] }
noinline wide(int n) { return utf16("x😀zy")[n:-1] }
a=forward(1)
b=suffix(2)
print(a,b,choose(1,true),choose(1,false),wide(1),wide(1).len())
print(suffix(6).len())
""", "bcdef cdef bc vwxyz 😀z 3\n0\n")

    def test_caller_text_view_results_across_call_frames(self):
        self.output("""
noinline suffix(str text,int n) {return text[n:]}
noinline forward(str text,int n) {return suffix(text,n)}
noinline wide(utf16 text,int n) {return text[n:]}
text="abcdef"
a=forward(text,1)
b=suffix(text,2)
print(a,b,text)
view=wide(utf16("x😀z"),1)
print(view,view.len())
""", "bcdef cdef abcdef\n😀z 3\n")

    def test_multiple_text_view_origins_across_call_frames(self):
        self.output("""
noinline choose(str a,str b,bool left) {if left {return a[1:]}; return b[1:]}
noinline identity(str_view x) {return x}
noinline str_view literal() {return "abc"}
a="xabc"; b="ydef"
print(identity(choose(a,b,true)),identity(choose(a,b,false)),literal(),a,b)
""", "abc def abc xabc ydef\n")

    def test_flat_product_text_and_real_arguments_across_frames(self):
        self.source("""
dataclass Numbers {
    int a; int b; int c; int d; int e; int f; int g; float x; double y
}
dataclass Packet { Numbers n; str_view raw; utf16 wide; int tail; float z }
noinline score(Packet p,int extra) {
    return p.n.a+p.n.b+p.n.c+p.n.d+p.n.e+p.n.f+p.n.g+
           (int)p.n.x+(int)p.n.y+(int)p.z+p.raw.len()+p.wide.len()+p.tail+extra
}
noinline relay(Packet p,int extra) {
    print(p.n.a,p.n.g,p.n.x,p.n.y,p.raw,p.wide,p.tail,p.z)
    return score(p,extra)
}
noinline make_view(str text,int start) {return text[start:]}
text="abcd"
p=Packet(Numbers(1,2,3,4,5,6,7,2.5,3.75),make_view(text,1),utf16("é𐐨"),19,4.5)
print(relay(p,10),score(p,20),text)
""")
        expected = b"1 7 2.5 3.75 bcd \xc3\xa9\xf0\x90\x90\xa8 19 4.5\n72 82 abcd\n"
        self.assertEqual(self.command("run").stdout, expected)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target,"--asm")
                self.assertEqual(image,self.build(target,"--no-cache")[0])
                self.expect(target,expected)

    def test_flat_product_arguments_spill_mixed_float_pairs(self):
        for gp in (0,7,8,9):
            # More than eight floating leaves, so both integer-register and
            # stack fallback rules are exercised inside a single product.
            integers = [(f"int a{j}",str(j+1)) for j in range(gp)]
            floats = [(f"{'float' if j%2 else 'double'} r{j}",str((j+1)*0.125))
                      for j in range(12)]
            fields = integers+floats+[("str raw",'"xy"'),("utf16 wide",'utf16("é𐐨")')]
            header = "; ".join(name for name,_ in fields)
            values = ", ".join(value for _,value in fields)
            refs = ",".join("p."+name.split()[-1] for name,_ in fields)
            self.source(f"""
dataclass Packet {{{header}}}
noinline leaf(Packet p) {{ return p.r11+(float)p.r10 }}
noinline report(Packet p) {{ print({refs}); return leaf(p) }}
p=Packet({values})
print(report(p),leaf(p))
""")
            expected = self.command("run").stdout
            for target in TARGETS:
                with self.subTest(gp=gp,target=target):
                    self.build(target)
                    self.expect(target,expected)

    def test_coalesced_native_copies_keep_loop_snapshots(self):
        source = """
noinline show(str text,int start,int n) {
    stable=text[start:]
    alias=stable
    prior=text[0:0]
    int previous=0
    for i in 1..n {
        old=prior
        number=previous
        current=text[i:]
        prior=current
        previous=i*2
        print(alias,old,current,number,previous,sep="|")
    }
    print(alias,prior)
}
show("abcdef",2,4)
"""
        self.source(source)
        want = b"cdef||bcdef|0|2\ncdef|bcdef|cdef|2|4\ncdef|cdef|def|4|6\ncdef|def|ef|6|8\ncdef ef\n"
        self.assertEqual(self.command("run").stdout,want)
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target)
                self.expect(target,want)

    def test_strip_byte_sets_in_contiguous_views(self):
        rng = random.Random(42608)
        source = ["""
check(str text, str chars) {
    print(text.strip(chars), text.lstrip(chars), text.rstrip(chars), sep="|")
}
ascii sample = "++word++"
print(sample.strip("+"))
"""]
        want = ["word\n"]
        cases = [("", ""), ("", "a"), ("a", ""), ("aaaa", "a"), ("\0\tword\t\0", "\0\t")]
        for _ in range(45):
            alphabet = "a\0z\x7f"
            text = "".join(rng.choices(alphabet, k=rng.randrange(64)))
            chars = "".join(rng.choices(alphabet, k=rng.randrange(9)))
            cases.append((text, chars))
        for text, chars in cases:
            value = encoded(text, rng.choice([-5, -2, -1, 1, 2, 4]))
            sample = encoded(chars, rng.choice([-3, -1, 1, 2, 5]))
            source.append(f"check({value}, {sample})")
            raw, remove = text.encode(), chars.encode()
            want.append(b"|".join([raw.strip(remove), raw.lstrip(remove), raw.rstrip(remove)]).decode() + "\n")
        self.source("\n".join(source))
        for arch in TARGETS:
            with self.subTest(target=arch):
                cold, listing = self.build(arch, "--asm", "--no-cache", "-j1")
                self.assertIn(b"check:", listing)
                self.assertEqual(self.build(arch, "-j4")[0], cold)
                self.expect(arch, "".join(want).encode())

    def test_strip_encoded_scalar_sets(self):
        rng = random.Random(630992)
        source = ["""
from8(utf8 text, utf8 chars) { print(text.strip(chars), text.lstrip(chars), text.rstrip(chars), sep="|") }
from16(utf16 text, utf16 chars) { print(text.strip(chars), text.lstrip(chars), text.rstrip(chars), sep="|") }
"""]
        want = []
        cases = [
            ("", ""), ("a", ""), ("", "é😀"), ("é😀", "é😀"),
            ("éêé", "ê"), ("𐐀😀𐐨", "𐐨"), ("😀🧪é🧪😀", "😀🧪"),
            ("\0𐐀\0", "\0"), ("x😀x", "💗"), ("Ὠ\u2002é\u2002Ὠ", "Ὠ\u2002"),
        ]
        alphabet = "ax\0éê♧♤💗𐐀𐐨😀🧪"
        for _ in range(46):
            chars = "".join(rng.choices(alphabet, k=rng.randrange(8)))
            body = "".join(rng.choices(alphabet, k=rng.randrange(24)))
            left = "".join(rng.choices(chars, k=rng.randrange(9))) if chars else ""
            right = "".join(rng.choices(chars, k=rng.randrange(9))) if chars else ""
            cases.append((left + body + right, chars))
        for text, chars in cases:
            for bits in [8, 16]:
                source.append(f"from{bits}({literal(text)}, {literal(chars)})")
                want.append("|".join([text.strip(chars), text.lstrip(chars), text.rstrip(chars)]) + "\n")
        self.source("\n".join(source))
        for arch in TARGETS:
            with self.subTest(target=arch):
                cold, listing = self.build(arch, "--asm", "--no-cache", "-j1")
                self.assertIn(b"from8:", listing)
                self.assertIn(b"from16:", listing)
                self.assertEqual(self.build(arch, "-j4")[0], cold)
                self.expect(arch, "".join(want).encode())

    def test_default_unicode_whitespace(self):
        source, expected = test_utf16.unicode_trim_case()
        self.source(source)
        for arch in TARGETS:
            with self.subTest(target=arch):
                cold, listing = self.build(arch, "--asm", "--no-cache", "-j1")
                self.assertIn(b"narrow:", listing)
                self.assertIn(b"wide:", listing)
                self.assertEqual(self.build(arch, "-j4")[0], cold)
                self.expect(arch, expected)

    def test_noncontiguous_search_and_relations(self):
        rng = random.Random(3428121)
        source = [checker("str")]
        expected = []
        for i in range(95):
            alphabet = "ab\0z"[:1 + i % 4]
            text = "".join(rng.choices(alphabet, k=rng.randint(0, 240)))
            start = rng.randint(0, len(text))
            pattern = text[start:start + rng.randint(0, 100)]
            if i % 3 == 1:
                pattern = "".join(rng.choices(alphabet, k=rng.randint(0, 75)))
            elif i % 3 == 2:
                pattern = text
            x = encoded(text, rng.choice([-9, -2, -1, 1, 2, 3]))
            y = encoded(pattern, rng.choice([-4, -2, -1, 1, 2, 5]))
            source.append(f"check({x}, {y})")
            expected.append(report(text, pattern))
        self.output("\n".join(source), "".join(expected))

    def test_search_unaligned_surrogates_and_code_units(self):
        rng = random.Random(94772)
        source = [checker("utf16")]
        expected = []
        for i in range(72):
            alphabet = "ab\0Āλ🧪\ufffe😀"[:1 + i % 8]
            text = "".join(rng.choices(alphabet, k=rng.randint(0, 140)))
            start = rng.randint(0, len(text))
            pattern = text[start:start + rng.randint(0, 70)]
            if i % 3 == 1:
                pattern = "".join(rng.choices(alphabet, k=rng.randint(0, 75)))
            elif i % 3 == 2:
                pattern = text
            source.append(f"check({literal(text)}, {literal(pattern)})")
            expected.append(report(text, pattern, True))
        self.output("\n".join(source), "".join(expected))

    def test_long_periodic_inputs_and_nonoverlap(self):
        cases = [
            ("a" * 220000, "a" * 4096 + "b"),
            ("a" * 220000, "a" * 4096),
            ("ab" * 130000, "ba" * 5000),
            ("ab" * 60000 + "ac", "ab" * 10000 + "ac"),
            ("a" * 200000 + "x", "x"),
            ("aaaaa", "aa"), ("", ""), ("", "a"), ("a", ""),
        ]
        source = [checker("str")]
        for x, y in cases:
            source.append(f'check("{x}", "{y}")')
        self.source("\n".join(source))
        expected = "".join(report(x, y) for x, y in cases)
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target)
                self.assertEqual(image, self.build(target, "--no-cache")[0])
                self.expect(target, expected.encode())

    def test_only_one_byte_search_helper(self):
        self.source(checker("str") + 'check("abab", "ab")')
        for target in TARGETS:
            with self.subTest(target=target):
                _, listing = self.build(target, "--asm")
                self.assertEqual(listing.count(b"\nrt_search8:\n"), 1)
                self.assertNotIn(b"rt_search16:", listing)
                self.assertIn(b"rt_search8", self.command("lower", "--target=" + target).stdout)

    def test_contiguous_literal_and_dynamic_bounds(self):
        source = ["""
report(str text) {
    print(text.len(), text, text.count("a"), 'a' in text, 'a' not in text)
    if text.len() > 0 { print(text[0], text[-1]) }
    checksum = 0
    for c in text { checksum += c }
    print(checksum)
}
"""]
        expected = []
        text = "this is a small example 001"
        edges = [None, -100, -3, -1, 0, 8, 50]
        rng = random.Random(5529)
        cases = list(itertools.product(edges, edges, [0, 1, 3]))
        for start, end, offset in rng.sample(cases, 110):
            item = text[start:end][offset:]
            left = "" if start is None else str(start)
            right = "" if end is None else str(end)
            source.append(f'report("{text}"[{left}:{right}][{offset}:])')
            expected.append(f"{len(item)} {item} {item.count('a')} {'a' in item} {'a' not in item}\n".lower())
            if item:
                expected.append(f"{ord(item[0])} {ord(item[-1])}\n")
            expected.append(f"{sum(item.encode())}\n")
        self.output("\n".join(source), "".join(expected))

    def test_slice_bound_failures_keep_handlers_and_line_numbers(self):
        self.output("""
show(str text, int x, int y) {
    match text[x:y] { ok(v) => print(v) panic(e) => print(e) }
}
show("abcdef", 0, 4)
show("abcdef", 1, 100)
show("abcdef", -1, 0)
show("abcdef", -1, -1)
show("abcdef", 1, -2)
show("abcdef", 0, 1)
""", "abcd\nbcdef\nOutOfBounds\nOutOfBounds\nOutOfBounds\na\n")
        self.source('fail(str text) { panic(copy(text[1:-1])) }\nfail("xcodey")')
        for target in TARGETS:
            with self.subTest(target=target):
                self.build(target)
                self.expect(target, b"", 1, b"panic at line 1: code\n")
        self.source('fail(str text) { panic(text[1:-1]) }\nfail("xcodey")')
        for target in ("x86-64-v3", *TARGETS):
            with self.subTest(target=target):
                invalid = self.command("check", "--target=" + target, status=1)
                self.assertIn(b"a string failure requires whole text", invalid.stderr)

    def test_explicit_copy_of_static_immutable_text_spans(self):
        self.source("""
utf8 err(OutOfMemory) cut(utf8_view x) { return copy(x) }
utf16 err(OutOfMemory) wide(utf16_view x) { return copy(x) }
a = utf8("abcd")
b = utf16("hello")
print(cut(a[1:3]),wide(b[1:4]))
print(cut(a[0:1]),wide(b[0:2]))
""")
        for target in TARGETS:
            with self.subTest(target=target):
                image, _ = self.build(target, "--require-algebraic-result", "--no-cache")
                self.expect(target, b"bc ell\na he\n")
                self.assertEqual(image, self.build(target, "--require-algebraic-result")[0])

    def test_utf8_validation_boundaries_and_slice_provenance(self):
        source = ["""
validate(str s) {
    match ascii(s) { ok(x) => print(x.len()) err(e) => print(e) }
    match utf8(s) { ok(x) => print(x.len()) err(e) => print(e) }
}
"""]
        expected = []
        cases = [bytes([x]) for x in range(256)]
        for raw in ["λ".encode(), "🧪".encode(), bytes.fromhex("ed9fbf"), bytes.fromhex("f48fbfbf")]:
            cases.extend(raw[:k] for k in range(len(raw) + 1))
        cases.extend(bytes.fromhex(raw) for raw in [
            "e08080", "c080", "eda080", "f4908080", "f5808080", "808080", "efbfbe", "f0908080",
        ])
        for data in cases:
            source.append(f"validate({bytes_literal(data)})")
            for encoding in ["ascii", "utf-8"]:
                try:
                    data.decode(encoding)
                    expected.append(str(len(data)))
                except UnicodeDecodeError:
                    expected.append("InvalidEncoding")
        self.output("\n".join(source), "\n".join(expected) + "\n")
        self.output(r"""
s = "xa\xf0\x9f\x98\x80by"
v = utf8(s[1:-1])
print(v, v[1:-1], v.len())
match v[2:] { err(e) => print(e) }
match v[:4] { err(e) => print(e) }
""", "a😀b 😀 6\nInvalidEncoding\nInvalidEncoding\n")

    def test_utf16_slice_boundaries_and_chunked_output(self):
        text = "a" * 252 + "🧪λ🐝㍍\0" + "🥝aλ日" * 900 + "z"
        self.output("""
show(utf16 s) {
    print(s, s[:], s.len())
    match s[253:] { err(e) => print(e) }
    match s[:253] { err(e) => print(e) }
    print(s[252:254], s[-1])
}
""" + f"show({literal(text)})", f"{text} {text} {len(units(text))}\nInvalidEncoding\nInvalidEncoding\n🧪 122\n")

    def test_stripping_and_chunked_views(self):
        cases = ["", "\t\r\n \v\f", "\t a\nb", "foo\n", " \t" + "a\0b" * 1000 + "\t \n"]
        source = ['show(str x) { print(x.strip(), x.lstrip(), x.rstrip(), sep="|") }']
        for text in cases:
            data = ("x" + text + "y").encode()
            source.append(f"show({bytes_literal(data)}[1:-1])")
        self.output("\n".join(source), "".join(f"{t.strip()}|{t.lstrip()}|{t.rstrip()}\n" for t in cases))
