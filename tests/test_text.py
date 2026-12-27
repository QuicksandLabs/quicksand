import subprocess
from example_runner import emulator
from support import CompilerCase


class TextTests(CompilerCase):
    def test_local_formatting_through_copies(self):
        self.output("""
display(int n) heap(0) {
    label = f"#{n}"
    alias = label
    print(alias, label, alias.len(), alias.startswith("#"), label != "")
}
display(-2147483648)
""", "#-2147483648 #-2147483648 12 true true\n")

    def test_interpolated_values_survive_later_calls(self):
        self.output("""
dataclass Msg { int id; str label }
box(int i) {
    label = f"item {i}"
    return Msg(i, label)
}
pair(int i) {
    left = f"left {i}"
    right = f"right {i}"
    return (left, right)
}
id(str x) { return x }
forward(int i) {
    text = f"forwarded {i}"
    return id(text)
}
items(int n) {
    list(str) result = []
    for i in 1..n {
        name = f"id {i}"
        result.append(name)
    }
    return result
}
a = box(123)
b = pair(123)
c = forward(123)
d = items(5)
print(box(456).label, pair(456), forward(456), items(2))
print(a.label, b, c, d)
""", "item 456 (left 456, right 456) forwarded 456 [id 1, id 2]\n"
             "item 123 (left 123, right 123) forwarded 123 [id 1, id 2, id 3, id 4, id 5]\n")

    def test_escaping_formatted_text_does_not_become_a_stack_view(self):
        for close in ["return label", "return copy(label[:])", "return copy(label.strip())",
                      "return label * 1", "return id(label)", "return (label, n)"]:
            with self.subTest(operation=close):
                self.output(f"""
id(str x) {{ return x }}
escape(int n) heap(0) {{
    label = f"n={{n}}"
    {close}
}}
match escape(5) {{ err(e) => print(e) }}
""", "OutOfMemory\n")

    def test_stack_formatting_loop_and_no_argument_call(self):
        self.output("""
ping() { return 1 }
many(int n) heap(0) {
    for i in 1..n {
        label = f"number {i}!"
        print(label, ping())
    }
}
many(3)
""", "number 1! 1\nnumber 2! 1\nnumber 3! 1\n")

    def test_fixed_interpolation_without_heap(self):
        self.output("""
show(int left, uint64 right, double d, bool f) heap(0) {
    print(f"{left} / {right} / {d} / {f}")
    print(f"v={left}".len(), f"{left} is".endswith("is"))
    print(left, right, sep=f"({f})", end=f"[{d}]")
}
show(-2147483648, 18446744073709551615, -1.7976931348623157e308, false)
""", "-2147483648 / 18446744073709551615 / -1.7976931348623157e+308 / false\n13 true\n"
             "-2147483648(false)18446744073709551615[-1.7976931348623157e+308]")

    def test_interpolation_outlives_return_and_no_scoped_escape(self):
        self.output("""
tag(int n) { return f"tag({n})" }
msg(str text, int n) heap(32) { return f"{text}:{n}!" }
check() {
    labels = [tag(i) for i in 0..50]
    print(labels[0], labels[50])
    print(msg("test", 19))
    match msg("this one is much longer", 19) { err(e) => print(e) }
}
check()
""", "tag(0) tag(50)\ntest:19!\nOutOfMemory\n")
        self.reject('tag(int n) { apply (alloc = arena) { return f"{n}" } }\nprint(tag(9))',
                    "cannot outlive")
        self.output('tag() { apply (alloc = arena) { return f"answer {6 * 7}" } }\nprint(tag())',
                    "answer 42\n")

    def test_encoding_and_taint(self):
        self.output(r"""
ascii x = f"v={7}"
utf8 y = f"λ{x}"
print(x, y, f"zeros:\0{y}".len())
label = comptime f"day {24 * 60 * 60}"
print(label)
""", "v=7 λv=7 12\nday 86400\n")
        self.reject('ascii x = f"λ{7}"', "cannot convert")
        self.reject('str text = f"{read_line(stdin)}"', "tainted")
        self.reject('ascii text = f"{read_line(stdin).len()}"', "tainted")

    def test_interpolation_dynamic_and_cached(self):
        for n in [0, -200, 37, 0]:
            self.source(f"""
show(int n) {{ print(f"i={{n}}, {{n % 2 == 0}}", f"x{{n}}y".len()) }}
main() {{ show({n}) }}
""")
            self.command("build")
            self.command("build", "--no-cache", "-o", "fresh")
            self.assertEqual((self.work / "fresh").read_bytes(), (self.work / "main").read_bytes())
            expected = f"i={n}, {str(n % 2 == 0).lower()} {2 + len(str(n))}\n"
            self.assertEqual(self.command("run").stdout.decode(), expected)

    def test_chain_allocates_once_and_in_order(self):
        self.output("""
mark(str s) { print(s, end=""); return s }
combine(str a, str b, str c) heap(32) { return mark(a) + mark(b) + mark(c) }
grow(str a, str b) heap(32) {
    text = a
    text = text + b + text
    return text
}
print(combine("a","b","c"), grow("1","2"))
""", "abcabc 121\n")

    def test_chain_propagates_before_allocation(self):
        self.output("""
part(str s, bool stop) {
    print(s, end="")
    if stop { return err("stopped") }
    return s
}
combine(bool stop) heap(0) {
    return part("a", false) + part("b", false) + part("c", stop) + part("d", false)
}
match combine(true) { err(e) => print(e) }
match combine(false) { err(e) => print(e) }
""", "abcstopped\nabcdOutOfMemory\n")

    def test_constant_queries_and_mixed_chains(self):
        self.output("""
let text = "one" + "-" + "two" + "-" + "three"
prove assert text == "one-two-three"
mark(int n) { print(n); return n }
cat(str a) { return a + ("x" + a) + a + "q" }
print(cat("p"), mark(1) + mark(2) + mark(3))
print(true && true && false, false || false || true)
""", "1\n2\n3\npxppq 6\nfalse true\n")
        self.reject('x = "a"\nx = x && "b"', "condition requires bool")

    def test_chain_reuse_keeps_all_arguments(self):
        for text in ["first", "second", "first"]:
            self.source(f"""
chain(str a, str b) {{ return a + "|" + b + "|" + a + "|" + b }}
main() {{ print(chain("{text}", "tail")) }}
""")
            self.command("build")
            self.command("build", "--no-cache", "-o", "direct")
            self.assertEqual((self.work / "direct").read_bytes(), (self.work / "main").read_bytes())
            self.assertEqual(self.command("run").stdout.decode(), f"{text}|tail|{text}|tail\n")

    def test_owned_string_mutation_requires_independent_copy(self):
        for mutation in ('text += "!"', 'text *= 2', 'text[0] = 65', 'text = text + "b"'):
            self.reject('text = read_line(stdin)\nsaved = text\n' + mutation +
                        '\nprint(saved,text)', "use of moved value")
        self.output('text = "abc"\nsaved = copy(text)\ntext += "!"\nprint(saved,text)', "abc abc!\n")

    def test_repetition_and_growth(self):
        self.output("""
print(3 * "ab", "ab" * 3, "ab" * 0, -1 * "no", sep=":")
repeat(str x, int n) {
    text = copy(x)
    text *= n
    print(text, x * n, n * x, sep=":")
    text += text
    text = text + "!"
    print(text, x)
}
repeat("ab", 3)
repeat("q", 0)
repeat("x", -1)
""", "ababab:ababab::\nababab:ababab:ababab\nabababababab! ab\n::\n! q\n::\n! x\n")

    def test_native_repeat_preserves_empty_unit_growth_and_wide_contents(self):
        self.source("""
noinline triple(str text) { return text*3 }
noinline repeat_owned(str text, int n) {
    mut result = text+"!"
    let alias = copy(result)
    result *= n
    return result,alias
}
noinline unit_copy(str text) heap(0) { return text*1 }
noinline empty_copy(str text) heap(0) { return text*0 }
noinline wide_repeat(utf16 text) { return text*2 }
utf16 text = "é𐐨"
print(triple("ab"),unit_copy("ab"),empty_copy("ab"),sep="|")
print(repeat_owned("ab",3),repeat_owned("ab",1),repeat_owned("ab",0),repeat_owned("ab",-1))
print(wide_repeat(text))
""")
        expected=b"ababab|ab|\n(ab!ab!ab!, ab!) (ab!, ab!) (, ab!) (, ab!)\n" + "é𐐨é𐐨\n".encode()
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        lower=self.command("lower").stdout
        self.assertGreaterEqual(lower.count(b"repeat into native whole-text header"),2)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_repeat_native>",asm)
        self.assertNotIn(b"<rt_repeat_owned_native>",asm)

    def test_runtime_repetition_of_owned_source_and_mixed_origins(self):
        self.source("""
noinline repeat_chain(str text, int n) {
    let src=text+"!"
    let a=src*n
    let b=a*n
    print(src, a, b, sep="|")
}
noinline repeat_return(str text, int n) {
    let src=text+"?"
    return src*n
}
noinline repeat_mixed(str text, int n, bool fresh) {
    mut src=text
    if fresh { src=text+"!" }
    print(src*n)
}
repeat_chain("ab",2)
repeat_chain("ab",1)
repeat_chain("ab",0)
repeat_chain("ab",-1)
print(repeat_return("cd",2),repeat_return("cd",1),repeat_return("cd",0),sep="|")
repeat_mixed("xy",1,false)
repeat_mixed("xy",1,true)
""")
        expected=b"ab!|ab!ab!|ab!ab!ab!ab!\nab!|ab!|ab!\nab!||\nab!||\ncd?cd?|cd?|\nxy\nxy!\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        lower=self.command("lower").stdout
        self.assertGreaterEqual(lower.count(b"repeat into native whole-text header"),3)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_repeat_owned_native>",asm)
        self.assertIn(b"<rt_unique_repeat_native>",asm)
        self.assertIn(b"<rt_text_repeat>",asm)

    def test_native_repeat_borrows_source_and_allocates_independent_result(self):
        self.source("""
noinline repeat_borrowed(str text,int n) {
    let result=text*n
    print(text,result,sep="|")
}
noinline repeat_wide(utf16 text,int n) {
    let result=text*n
    print(text,result,sep="|")
}
utf16 wide="é𐐨"
repeat_borrowed("ab",1)
repeat_borrowed("ab",2)
repeat_borrowed("ab",0)
repeat_wide(wide,1)
repeat_wide(wide,2)
repeat_wide(wide,0)
""")
        expected="ab|ab\nab|abab\nab|\né𐐨|é𐐨\né𐐨|é𐐨é𐐨\né𐐨|\n".encode()
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--no-cache").stdout,expected)
        report=self.command("lower").stdout
        for name in (b"repeat_borrowed",b"repeat_wide"):
            self.assertIn(b"noinline "+name+b", typed argument frame ABI",report)
        self.assertGreaterEqual(report.count(b"repeat into native whole-text header"),2)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_repeat_native>",asm)
        self.assertNotIn(b"<rt_text_repeat>",asm)
        self.assertNotIn(b"<rt_repeat_owned_native>",asm)

    def test_native_repeat_consumes_last_used_owner(self):
        self.source("""
noinline last(str text, int n) {
    let src = text+"?"
    return src*n
}
noinline last_wide(utf16 text, int n) {
    let src = text+"!"
    return src*n
}
utf16 wide = "é𐐨"
print(last("ab",2),last("ab",1),last("ab",0),last("ab",-1),sep="|")
print(last_wide(wide,2),last_wide(wide,1),last_wide(wide,0),sep="|")
""")
        expected = "ab?ab?|ab?||\né𐐨!é𐐨!|é𐐨!|\n".encode()
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run", "--no-cache").stdout, expected)
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_move_repeat_native>", asm)
        self.assertNotIn(b"<rt_repeat_owned_native>", asm)
        self.assertNotIn(b"<rt_copy_whole_text>", asm)

    def test_aliases_and_views(self):
        self.output(r"""
s = "a\0b"
s *= 3
other = copy(s)
backwards = copy(s[:])
s += backwards
print(s, backwards, other, sep="|")
s = s + s[:3]
print(s.len(), other.len())
s *= 0
print(s.len(), other, backwards, sep=":")
t = backwards
t += t
print(t)
""", "a\0b" * 3 + "a\0b" * 3 + "|" + "a\0b" * 3 + "|" + "a\0b" * 3 +
             "\n21 9\n0:" + "a\0b" * 3 + ":" + "a\0b" * 3 + "\n" + "a\0b" * 6 + "\n")

    def test_growth_in_tight_allocations(self):
        self.output("""
size(int n) heap(300KiB) {
    text = ""
    for i in 1..n { text += "az" }
    print(text.len(), text[0], text[-1], text.count("az"))
}
size(120000)
""", "240000 97 122 120000\n")

    def test_integer_count_types_and_oversize(self):
        for bits in [8, 16, 32, 64]:
            for prefix in ["", "u", "wrap ", "wrap u"]:
                ty = f"{prefix}int{bits}"
                self.output(f'{ty} n = 3\nprint("z" * n, n * "z")', "zzz zzz\n")
        self.output("""
uint64 n = 18446744073709551615
print(("" * n).len())
x = "xyz"
match x * n { err(e) => print(e, x) }
match n * "a" { err(e) => print(e) }
""", "0\nOutOfMemory xyz\nOutOfMemory\n")

    def test_raw_unit_updates_explicit_independent_copy(self):
        self.output(r"""
s = "abc\0"
t = copy(s)
s[-1] = 'q'
s[1]++
u = copy(s[:])
u[0] -= 1
print(s, u, t, t[3])
a = "abc"
a[0] = a[-1]
print(a)
""", 'accq `ccq abc\x00 0\ncbc\n')
        self.fails('s = "a"\ns[1] = 2', "OutOfBounds")
        self.fails('s = ""\ns[-1] = 2', "OutOfBounds")
        self.fails(r's = "\xff"; s[0]++', "IntegerOverflow")
        self.reject('s = "a"\ns[0] = 256', "does not fit")
        self.reject('s = "x"\ns[0] = read_line(stdin)[0]', "tainted")

    def test_writable_byte_iteration(self):
        self.output("""
next_word(word) {
    for x in word { x++ }
    return word
}
s = "abcd"
r = s[:]
print(next_word(copy(r)), s, r)
for byte in s {
    byte++
    byte += 1
}
print(s)
""", 'bcde abcd abcd\ncdef\n')
        self.reject('str a = "abc"\nfor c in a { c++ }', "immutable")
        self.reject('change(s) { for c in s { c++ } }\nchange("abc")', "requires a mutable string")
        self.reject('s = "abc"\nfor c in s { s += "!" }', "borrowed")
        self.fails('mutable(ascii) a = "a"\nfor c in a { c = 255 }', "InvalidEncoding", "err")

    def test_view_cannot_replace_whole_string_storage(self):
        source = """
noinline demo(str a, str b) {
    let source = a + b
    let view = source[1:]
    mut str other = a
    other = view
    print(other)
}
demo("a","bc")
"""
        self.reject(source, "string view cannot replace a whole string binding")
        self.reject(source.replace("mut str other = a\n    other = view", "let str other = view"),
                    "string view cannot initialize a whole string binding")
        self.output(source.replace("other = view", "other = copy(view)"), "bc\n")
        self.output(source.replace("mut str other = a\n    other = view", "let str_view other = view"), "bc\n")

    def test_access_qualifiers(self):
        self.output("""
edit(mutable(str) word) { word[0] = 'Z'; return word }
repeat(growable(str) word) { word += word; return word }
read(str word) { return word[0] }
mutable(str) a = "ab"
growable(str) b = "cd"
print(read(a), read(b), edit(a), edit(b), repeat(b), a, b, edit(copy("xy")))
""", "97 99 Zb Zd cdcd ab cd Zy\n")
        self.output("""
let mutable(ascii) text = "ABC"
text[1] = 90
print(text, text[1])
""", "AZC 90\n")
        self.reject('str s = "a"\ns[0] = 1', "requires a mutable string")
        self.reject('mut str s = "a"\ns[0] = 1', "requires a mutable string")
        self.reject('let mutable(str) s = "a"\ns = "b"', "immutable")
        self.reject('mutable(str) s = "ab"\ns += "x"', "requires a growable string")
        self.reject('mutable(str) s = "ab"\ns = s + "x" + "y"', "requires a growable string")
        self.reject('mutable(int) x = 1', "requires a string type")
        self.reject('tainted ascii t = "é"', "not valid ascii")
        self.reject('tainted utf8 t = "\\xff"', "not valid utf8")
        self.reject('growable(str) x = "a"\nstr x = "b"', "reassignment changes")

    def test_forwarded_access_and_encoding(self):
        chain = """
write(s) { s[0] = 65; return s }
forward(s) { return write(s) }
relay(s) { return forward(s) }
"""
        self.output(chain + 's = "cat"\nprint(relay(s), s)', "Aat cat\n")
        self.reject(chain + 'print(relay("cat"))', "requires a mutable string")
        self.reject(chain + 'let s = "cat"\nprint(relay(s))', "requires a mutable string")
        self.reject('edit(mutable(str) s) { s[0] = 0 }\nmutable(utf8) v = "é"\nedit(v)',
                    "requires a mutable string")
        self.reject('edit(mutable(utf8) s) { s[0] = 0 }\nmutable(ascii) v = "a"\nedit(v)',
                    "requires a mutable string")
        self.reject('edit(growable(str) s) { s += "!" }\nmutable(str) v = "a"\nedit(v)',
                    "requires a growable string")
        self.output('edit(copy s) { s[0] = 65; return s }\nprint(edit("cat"))', "Aat\n")

    def test_encoding_edits_are_atomic(self):
        self.output("""
edit(mutable(utf8) s) { s[1] = 168; return s }
invalid(mutable(utf8) s) { s[0] = 0 }
bad(mutable(ascii) s) { s[0] = 128 }
mutable(utf8) x = "é"
mutable(ascii) a = "a"
print(edit(x), x)
match invalid(x) { err(e) => print(e, x) }
match bad(a) { err(e) => print(e, a) }
""", "è é\nInvalidEncoding é\nInvalidEncoding a\n")

    def test_exhaustive_utf8_edit_boundaries(self):
        data = "Q\x7f\x80\u07ff\u0800\ud7ff\ue000\uffff\U00010000\U0010ffffZ".encode()
        source = "".join(f"\\x{byte:02x}" for byte in data)
        self.source("""
edit(mutable(utf8) s, int i, uint8 byte) {
    s[i] = byte
    return s[i]
}
mutable(utf8) text = "%s"
for i in 0..(text.len() - 1) {
    for byte in 0..255 {
        match edit(text, (int) i, (uint8) byte) {
            ok(x) => print(x)
            err(_) => print(-1)
        }
    }
}
print(text)
""" % source)
        expected = []
        for index in range(len(data)):
            for byte in range(256):
                changed = data[:index] + bytes([byte]) + data[index + 1:]
                try:
                    changed.decode()
                    expected.append(str(byte))
                except UnicodeDecodeError:
                    expected.append("-1")
        self.assertEqual(self.command("run").stdout, ("\n".join(expected) + "\n").encode() + data + b"\n")

    def test_typed_text_and_count_errors(self):
        self.output("""
growable(ascii) a = "ab"
growable(utf8) b = "λ"
a *= 2
b = b * 2
print(a, b, a.len(), b.len())
""", "abab λλ 4 4\n")
        self.reject('print("ab" * "ab")', "requires an integer count")
        self.reject('print(true * "ab")', "requires an integer count")
        self.reject('print(3.25 * "ab")', "requires an integer count")
        self.reject('let a = "ab"\na *= 2', "immutable binding")
        self.reject('growable(ascii) a = "x"\na += "λ"', "not valid ascii")
        self.reject('s = "a"\ns *= read_line(stdin).len()', "tainted count")

    def test_input_growth_and_explicit_copy(self):
        self.source("""
word = read_line(stdin)
saved = copy(word)
word += word
word *= 2
print(saved.len(), word.len(), word[0], word[-1])
""")
        for length in [1, 14, 15, 16, 24, 25, 4095, 4096, 4097, 32767, 128931]:
            with self.subTest(length=length):
                data = b"a" * length + b"z\n"
                self.assertEqual(self.command("run", stdin=data).stdout,
                                 f"{length + 1} {4 * (length + 1)} 97 122\n".encode())

    def test_utf8_case_conversion(self):
        cases = [
            "Hello",
            "café façade",
            "ß ﬀ ǰ ΐ",
            "ſı ſ",
            "ΛΟΓΟΣ ΣΑ ΟΣ ΣΣ",
            "ΑΣ\u2027Β ΑΣ\u055fΒ ΑΣ\ufe55Β ΑΣ\u05f3Β ΑΣ\ufe50Β",
            "ǆen ǅ ǈ ǉ Ǉ",
            "ªµº",
            "straße",
            "",
            "ßßß",
        ]
        for text in cases:
            with self.subTest(text=text):
                literal = '"' + "".join(f"\\u{{{ord(c):x}}}" for c in text) + '"'
                self.output(f"""
utf8 s = {literal}
print(s.upper())
print(s.lower())
print(s.upper().len(), s.lower().len())
""", f"{text.upper()}\n{text.lower()}\n{len(text.upper().encode())} {len(text.lower().encode())}\n")
        self.output(r'utf8 s = "K\u{212a}\u{212b}"' + "\nprint(s.upper())\nprint(s.lower())",
                    "K\u212a\u212b\nkk\u00e5\n")
        self.output("""
let utf8 s = "café"
mut growable(utf8) t = s
t += " ß"
mut u = t.upper()
u += "!"
print(u, t)
""", "CAFÉ SS! café ß\n")
        self.source("s = utf8(read_line(stdin))\nprint(s.upper(), s.lower())")
        self.assertEqual(self.command("run", stdin="ßAς\n".encode()).stdout,
                         "SSAΣ ßaς\n".encode())
        self.output("""
f() heap(4096, static) {
    utf8 s = "ß"
    return s.upper()
}
print(f())
""", "SS\n")
        self.source('utf8 s = "é"\nprint(s.upper())')
        self.cross_output("É\n")

    def test_utf16_case_conversion(self):
        for text in ["", "CAFÉ Straße", "ß ﬀ ǰ ΐ", "ΛΟΓΟΣ ΟΣ‧Α", "𐐀𐐨 𐐷", "a\0ß"]:
            with self.subTest(text=text):
                literal = '"' + "".join(f"\\u{{{ord(c):x}}}" for c in text) + '"'
                upper, lower = text.upper(), text.lower()
                self.output(f"""
utf16 s = {literal}
utf16 upper = s.upper()
utf16 lower = s.lower()
print(upper)
print(lower)
print(upper.len(), lower.len())
""", f"{upper}\n{lower}\n{len(upper.encode('utf-16-le')) // 2} {len(lower.encode('utf-16-le')) // 2}\n")
        self.output("""
mut growable(utf16) text = "xß𐐨y"
let view = text[1:4]
let utf16 result = view.upper()
text += "!"
print(result, text)
print(result[1], result[2], result[3])
""", "SS𐐀 xß𐐨y!\n83 55297 56320\n")
        self.output("""
convert(utf16 text) heap(0) { return text.upper() }
utf16 text = "ß𐐨"
match convert(text) {
    ok(_) => print("unexpected")
    err(OutOfMemory e) => print(e)
}
print(text)
""", "OutOfMemory\nß𐐨\n")
        self.source('utf16 s = "é"\nprint(s.upper())')
        self.cross_output("É\n")

    def cross_output(self, expected):
        for target, machine in [("rv64gc", "riscv64"), ("armv8.2-a", "aarch64")]:
            with self.subTest(target=target):
                self.command("build", "--target=" + target)
                qemu = emulator(machine)
                if qemu:
                    result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                    self.assertEqual(result.stdout, expected.encode())

    def test_strip_explicit_character_sets(self):
        self.output("""
trim(str text, str chars) heap(0) { return text.strip(chars) }
print(trim("abxyba", "ab"), trim("xy", ""), trim("ab", "ab").len())
print("xabyxbax"[1:-1].lstrip("ab"), "xabyxbax"[1:-1].rstrip("ab"))
mut growable(str) text = "....hi...."
let part = copy(text.strip("."))
text[4] = 'X'
text += "!"
print(part, text)
""", "xy xy 0\nyxba abyx\nhi ....Xi....!\n")
        examples = [
            ("", "😀"),
            ("\0é\0", "\0"),
            ("😀é🧪é😀", "😀é"),
            ("é🧪é", ""),
            ("😀βéßβ😀😀", "β😀"),
            ("ééß日日é", "ß"),
            ("😀😀", "😀"),
            ("œİxİœ", "œİ"),
            ("ÆΩÆ", "Ж"),
            ("🧪", "𐀀"),
        ]
        source = []
        want = []
        def literal(value):
            return '"' + "".join(f"\\u{{{ord(scalar):x}}}" for scalar in value) + '"'
        for encoding in ["utf8", "utf16"]:
            for index, (text, chars) in enumerate(examples):
                source.extend([
                    f"{encoding} text_{encoding}_{index} = {literal(text)}",
                    f"{encoding} chars_{encoding}_{index} = {literal(chars)}",
                    f"print(text_{encoding}_{index}.strip(chars_{encoding}_{index}), "
                    f"text_{encoding}_{index}.lstrip(chars_{encoding}_{index}), "
                    f'text_{encoding}_{index}.rstrip(chars_{encoding}_{index}), sep="|")',
                ])
                want.append("|".join([text.strip(chars), text.lstrip(chars), text.rstrip(chars)]))
        self.output("\n".join(source), "\n".join(want) + "\n")
        for text, message in [
            ('print("a".strip("a", "b"))', "expected one positional argument"),
            ('print("a".lstrip(chars = "a"))', "expected one positional argument"),
            ('print("a".rstrip(0))', "cannot convert"),
        ]:
            self.reject(text, message)

    def test_packed_slice_bounds_preserve_encoded_failure(self):
        self.source("""
cut(int n) {
    utf8 text = "héllo"
    match text[:n] { err(e) => print(e) ok(value) => print(value) }
}
cut(2)
cut(3)
""")
        self.assertEqual(self.command("run").stdout, "InvalidEncoding\nhé\n".encode())
        self.assertIn(b"<rt_view_text_span>", self.command("build", "--asm", "--no-cache").stdout)

    def test_utf8_negative_slice_lint(self):
        self.source('utf8 s = "héllo"\nprint(s[-3:])')
        result = self.command("lint")
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"counts bytes", result.stderr)
        self.assertEqual(result.stderr.count(b"counts bytes"), 1)
        self.assertEqual(self.command("run").stdout, b"llo\n")
        self.assertIn(b"counts bytes", self.command("run").stderr)
        self.assertIn(b"counts bytes", self.command("run", "--no-cache").stderr)
        result = self.command("lint", "-Werror", status=1)
        self.assertIn(b"counts bytes", result.stderr)
        self.source('utf8 s = "héllo"\nprint(s[:-4])')
        self.assertIn(b"counts bytes", self.command("lint").stderr)
        self.fails('utf8 s = "héllo"\nprint(s[:-4])', "InvalidEncoding", "err")
        self.source('growable(utf8) s = "héllo"\nprint(s[-3:-1])')
        self.assertEqual(self.command("lint").stderr.count(b"counts bytes"), 1)
        self.assertEqual(self.command("run").stdout, b"ll\n")
        self.output("""
pick(x, int n) {
    utf8 s = "héllo"
    return s[-3:]
}
print(pick(1, 2), pick("a", 2))
""", "llo llo\n")
        result = self.command("lint")
        self.assertEqual(result.stderr.count(b"counts bytes"), 1)
        for source in [
            'ascii s = "hello"\nprint(s[-3:])',
            's = "héllo"\nprint(s[-3:])',
            'utf8 s = "héllo"\nprint(s[1:])',
            'utf8 s = "héllo"\nn = 3\nprint(s[-n:])',
            'utf16 s = "héllo"\nprint(s[-3:])',
        ]:
            with self.subTest(source=source):
                self.source(source)
                self.assertNotIn(b"counts bytes", self.command("lint").stderr)

    def test_aggregates_convert_like_print(self):
        self.output("""
union Shape { Circle(int r); Square(int side, str name); Empty() }
dataclass Box { Shape s; list(int) xs; bool ok; double w }
show(Box b) { return str(b) }
a = Box(Circle(3), [1, 2], true, 1.5)
b = Box(Square(2, "sq"), [], false, 2.0)
c = Box(Empty(), [3], true, 0.25)
t = (1, "a")
one = (2,)
print(f"{a}|{show(b)}|{c}|{t}|{one}")
print(a)
print(str(a).len(), str(t) == "(1, a)")
""", "Box(s=Circle(r=3), xs=[1, 2], ok=true, w=1.5)|"
             "Box(s=Square(side=2, name=sq), xs=[], ok=false, w=2.0)|"
             "Box(s=Empty(), xs=[3], ok=true, w=0.25)|(1, a)|(2,)\n"
             "Box(s=Circle(r=3), xs=[1, 2], ok=true, w=1.5)\n45 true\n")

    def test_lists_of_records_convert_like_print(self):
        self.output("""
dataclass P { str name; int age }
let ps = [P("a", 1), P("b", 2)]
print(str(ps))
print(f"people: {ps}!")
let grid = [[P("x", 0)], [], [P("y", 1), P("z", 2)]]
print(str(grid), f"{[(1, "q")]}")
let empty = ps[0:0]
print(str(empty), str(ps) == f"{ps}")
""", "[P(name=a, age=1), P(name=b, age=2)]\npeople: [P(name=a, age=1), P(name=b, age=2)]!\n"
     "[[P(name=x, age=0)], [], [P(name=y, age=1), P(name=z, age=2)]] [(1, q)]\n[] true\n")

    def test_aggregate_conversion_errors(self):
        for source, message in [
            ('k = 2\nf = (int x) { return x + k }\nfs = [(1, f)]\nprint(str(fs))', "cannot format a function value"),
            ('k = 2\nf = (int x) { return x + k }\nprint(str(f))', "cannot format a function value"),
            ('k = 2\nf = (int x) { return x + k }\nt = (1, f)\nprint(f"{t}")', "cannot format a function value"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
