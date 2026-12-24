import random

from support import CompilerCase
from test_utf16 import literal


class ReversalTests(CompilerCase):
    def test_literal_reversal(self):
        self.output('''
print("abc".reversed(), "".reversed(), "a".reversed())
utf8 narrow = "😀é中"
utf16 wide = "😀é中"
print(narrow.reversed(), wide.reversed())
''', "cba  a\n中é😀 中é😀\n")

    def test_reversal_strings_and_slices(self):
        self.output('''
noinline bytes(str text, int start, int end) {
    part = text[start:end]
    return part.reversed()
}
noinline narrow(utf8 text) {
    part = text[1:text.len()-1] ?? ""
    return part.reversed()
}
noinline wide(utf16 text) {
    part = text[1:text.len()-1] ?? ""
    return part.reversed()
}
print(bytes("012345", 1, 5))
print(narrow("!Aé中😀Z?"))
print(wide("!Aé中😀Z?"))
''', "4321\nZ😀中éA\nZ😀中éA\n")

    def test_random_unicode_scalars_and_lengths(self):
        rng = random.Random(59247)
        samples = ["", "a", "😀", "é😀中\0𐀀", "e\u0301", "\U0010ffff"]
        alphabet = "a\0é中😀𐀀\u0301\u2028"
        samples += ["".join(rng.choices(alphabet, k=rng.randrange(40))) for _ in range(40)]
        source = ['''
noinline narrow(utf8 text) { print(text.reversed(), text.len(), text.reversed().len(), sep="|") }
noinline wide(utf16 text) { print(text.reversed(), text.len(), text.reversed().len(), sep="|") }
''']
        wanted = []
        for text in samples:
            source += [f"narrow({literal(text)})", f"wide({literal(text)})"]
            for length in (len(text.encode()), len(text.encode("utf-16-le")) // 2):
                wanted.append(f"{text[::-1]}|{length}|{length}\n")
        self.output("\n".join(source), "".join(wanted))

    def test_list_slice_reversed_copies(self):
        self.output('''
noinline check(list(int) values, int start, int end) {
    part = values[start:end]
    result = part.reversed()
    print(values, part, result)
    result[0] = 99
    print(values, part, result)
    part.reverse()
    print(values, part)
}
check([1,2,3,4,5], 1, 4)
''', "[1, 2, 3, 4, 5] [2, 3, 4] [4, 3, 2]\n"
     "[1, 2, 3, 4, 5] [2, 3, 4] [99, 3, 2]\n"
     "[1, 2, 3, 4, 5] [4, 3, 2]\n")

    def test_generic_inference_and_non_scalar_lists(self):
        self.output("""
flip(x) { return x.reversed() }
dataclass Item { int id; str name }
items = [Item(1, "first"), Item(2, "second")]
names = ["one", "two", "three"]
print(flip("hello"), flip([1,2,3]), flip(names), flip(items))
print(names, items)
""", "olleh [3, 2, 1] [three, two, one] [Item(id=2, name=second), Item(id=1, name=first)]\n"
     "[one, two, three] [Item(id=1, name=first), Item(id=2, name=second)]\n")

    def test_native_layout_and_failure(self):
        self.source("""
noinline narrow(utf8 text, int lo, int hi) {
    return (text[lo:hi] ?? "").reversed()
}
noinline wide(utf16 text, int lo, int hi) {
    return (text[lo:hi] ?? "").reversed()
}
noinline bytes(str text, int lo, int hi) {
    return text[lo:hi].reversed()
}
noinline fail(utf8 text) heap(0) { return text.reversed() }
print(narrow("!é𐀀?", 1, 7), wide("!é𐀀?", 1, 4), bytes("abcde", 1, 4))
value = utf8("éX")
match fail(value) { err(e) => print(e) ok(v) => print(v) }
print(value)
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"<rt_reverse_native_byte>", b"<rt_reverse_native8>", b"<rt_reverse_native16>"):
            self.assertTextHelper(helper, listing)
        self.assertNotIn(b"<rt_reversed>", listing)
        self.assertEqual(self.command("run").stdout, "𐀀é 𐀀é dcb\nOutOfMemory\néX\n".encode())

    def test_no_step_and_no_reversal_arguments(self):
        self.reject('print("abc".reversed(1))', "expected no arguments")
        self.reject('print([1,2].reversed(1))', "expected no arguments")
        self.reject('print("abc"[::-1])', "slice steps are not supported")
