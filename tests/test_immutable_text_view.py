from support import CompilerCase


class ImmutableTextViews(CompilerCase):
    def test_view_mutation_requires_explicit_copy(self):
        for example in ('v[0] = 65', 'v += "!"', 'v *= 2'):
            self.reject(f's = "abc"\nv = s[:]\n{example}', "string views are immutable")
        self.reject('s = "abc"\nmutable(str) v = s[:]', "string views are immutable")
        self.reject('s = "abc"\nv = s[:]\nv = "x"\nv += "!"', "string views are immutable")
        self.output('s = "abc"\nv = s[:1]\nv = s[1:]\nprint(v)', "bc\n")
        self.output('''
s = "abc"
v = s[:]
mutable_copy = copy(v)
mutable_copy[0] = 65
mutable_copy += "!"
print(v, mutable_copy)
''', "abc Abc!\n")

    def test_string_failures_require_owned_text_not_implicit_retention(self):
        for outcome in ("err", "panic"):
            self.reject(f'fail(int n) {{ msg="value "+str(n); {outcome}(msg[6:]) }}\nfail(7)',
                        "a string failure requires whole text")
            self.reject(f'fail(str s) {{ {outcome}(s[1:]) }}\nfail("abc")',
                        "a string failure requires whole text")
        self.output('fail(int n) { msg="value "+str(n); err(copy(msg[6:])) }\n'
                    'match fail(7) { err(e)=>print(e) }', "7\n")

    def test_utf8_utf16_and_trim_views(self):
        self.reject('utf8 s = "éa"\nv = s[:]\nv[0] = 65', "string views are immutable")
        self.reject('utf16 s = "😀a"\nv = s[:]\nv += "!"', "string views are immutable")
        self.reject('s = " abc "\nv = s.strip()\nv += "!"', "string views are immutable")

    def test_alias_and_return_view_provenance(self):
        self.reject('s = "abc"\nv = s[:]\na = v\na[0] = 65', "string views are immutable")
        self.reject('noinline tail(str s) { return s[1:] }\nv = tail("abc")\nv += "!"', "string views are immutable")
        self.reject('id(x) { return x }\ns = "abc"\nv = id(s[:])\nv += "!"', "string views are immutable")
        self.output('''
noinline tail(str s) { return s[1:] }
v = copy(tail("abc"))
v += "!"
print(v)
''', "bc!\n")

    def test_source_change_and_last_use(self):
        self.reject('s = "abc"\nv = s[:]\ns += "!"\nprint(v)', "cannot be used after its source")
        self.reject('noinline f(str s, int start) { v = s[start:]; return v }\ns = "abc"\nv = f(s,1)\ns += "!"\nprint(v)', "cannot be used after its source")
        self.output('''
s = "abc"
v = s[:]
print(v)
s += "!"
print(s)
''', "abc\nabc!\n")

    def test_outer_view_cannot_survive_source_mutation_across_iterations(self):
        self.reject("""
s = "abc"
v = s[:]
for i in 1..2 {
    print(v)
    s += "!"
}
""", "across iterations")
        self.output("""
s = "abc"
for i in 1..2 {
    v = s[:]
    print(v)
    s += "!"
}
""", "abc\nabc!\n")

    def test_heap_free_read_only_views(self):
        self.output('''
noinline inspect(str s, int lo, int hi) heap(0) {
    v = s[lo:hi]
    print(v, v.len(), v[0])
}
inspect("abcdef", 2, 5)
''', "cde 3 99\n")

    def test_distinct_view_element_and_field_types(self):
        self.reject('s = "abc"\nxs = [s[:]]\nx = xs[0]\nx += "!"', "string views are immutable")
        self.reject('dataclass Item { str part }\ns = "abc"\nx = Item(s[:])', "string view cannot be stored")
        self.reject('dataclass Item { str_view part }\ns = "abc"\nx = Item(s[:])\np = x.part\np += "!"', "string views are immutable")
        self.output("""
dataclass Item { str_view part }
s = "abc"
x = Item(s[1:])
print(x.part, [x.part, s[:1]])
""", "bc [bc, a]\n")

    def test_aggregate_view_owners_and_split(self):
        self.reject('s = "abc"\na = [s[:]]\ns += "!"\nprint(a)', "cannot be used after its source")
        self.reject('s = "abc"\nt = "def"\na = [s[:], t[:]]\nt += "!"\nprint(a)', "cannot be used after its source")
        self.reject('dataclass Item { str_view part }\ns = "abc"\nx = Item(s[:])\ns += "!"\nprint(x.part)', "cannot be used after its source")
        self.reject('s = "a,b"\nparts = s.split(",")\ns += "!"\nprint(parts)', "cannot be used after its source")
        self.reject('s = "a,b"\nparts = s.split(",")\np = parts[0]\np += "!"', "string views are immutable")
        self.output('''
s = "a,b"
parts = [copy(p) for p in s.split(",")]
s += "!"
print(parts.join("|"), s)
''', "a|b a,b!\n")

    def test_returned_aggregate_retains_origin(self):
        self.reject('noinline f(str s) { return [s[:]] }\ns = "abc"\na = f(s)\ns += "!"\nprint(a)', "cannot be used after its source")
        self.output('''
noinline f(str s) { return [s[:]] }
a = f("abc")
print(a)
''', "[abc]\n")

    def test_generic_copy_returns_whole_string(self):
        self.output("""
owned(x) { return copy(x) }
s = "abc"
v = s[1:]
a = owned(v)
a += "!"
print(v, a)
""", "bc bc!\n")
        self.source("owned(x) { return copy(x) }")
        self.assertIn(b"copyable representation", self.command("lower", "--principal", "owned").stdout)

    def test_validation_keeps_view_identity_and_encoding(self):
        self.reject('s = "abc"\nv = utf8(s[:])\nv += "!"', "string views are immutable")
        self.reject('utf16 s = "abc"\nv = utf16_view(s[:])\nv += "!"', "string views are immutable")
        self.output('''
s = "abc"
v = utf8(s[:])
wide = utf16(v)
wide += "!"
print(v, wide)
''', "abc abc!\n")

    def test_alias_owner_change_is_not_a_hidden_copy(self):
        self.reject('s = "abc"\nt = s\nv = t[:]\nt += "!"\nprint(v)', "cannot be used after its source")
        self.output('s = "abc"\nt = s\nv = t[:]\nprint(v)\nt += "!"\nprint(t)', "abc\nabc!\n")

    def test_insert_pop_and_reversed_view_collections(self):
        self.reject('s = "abc"\nlist(str_view) a = []\na.append(s[:])\ns += "!"\nprint(a)', "cannot be used after its source")
        self.reject('s = "abc"\na = [s[:]]\nv = a.pop()\ns += "!"\nprint(v)', "cannot be used after its source")
        self.reject('s = "abc"\na = [s[:]]\nb = a.reversed()\ns += "!"\nprint(b)', "cannot be used after its source")
        self.output('''
s = "abc"
list(str_view) pieces = []
pieces.insert(0, s[1:])
print(pieces.pop(), pieces)
''', "bc []\n")

    def test_captured_view_retains_immutable_lifetime(self):
        self.reject('s = "abc"\nv = s[:]\nf = () { return v }\ns += "!"\nprint(f())', "cannot be used after its source")
        self.output('s = "abc"\nv = s[:]\nf = () { return v }\nprint(f())', "abc\n")

    def test_record_list_view_fields(self):
        self.output("""
dataclass Item { int id; str_view part }
s = "abc"
items = [Item(1, s[1:])]
print(items[0].part)
""", "bc\n")
        self.reject('dataclass Item { int id; str_view part }\ns = "abc"\nitems = [Item(1,s[:])]\ns += "!"\nprint(items)', "cannot be used after its source")

    def test_source_mutation_after_view_last_use_needs_no_second_allocation(self):
        self.output("""
noinline combine(str a, str b) { return a+b }
noinline run(str a, str b) heap(32) {
    text = combine(a,b)
    v = text[1:4]
    print(v)
    text[0] = 'X'
    print(text)
}
run("abc","def")
""", "bcd\nXbcdef\n")

    def test_local_text_borrow_cannot_escape(self):
        for expression in ("text[:]", "text.split(\",\")[0]", "text.lines()", "[text[:]]"):
            with self.subTest(expression=expression):
                self.reject(f"noinline f(int n) {{ text = str(n) + \",x\"; return {expression} }}\nprint(f(1))",
                            "a string view cannot escape its local owner")
        self.reject('noinline f(int n) { text = str(n); p = text[:]; return p }\nprint(f(1))',
                    "a string view cannot escape its local owner")
        self.reject('dataclass Piece { str_view part }\nnoinline f(int n) { text = str(n); return Piece(text[:]) }\nprint(f(1))',
                    "a string view cannot escape its local owner")
        self.output("""
noinline f(int n) { text = str(n) + ",x"; return copy(text[:1]) }
noinline g(str text) { return text[1:] }
noinline h(int n) { return "abc"[n:] }
noinline alias(str text) { value = text; return value[1:] }
print(f(7), g("xyz"), h(1), alias("abc"))
""", "7 yz bc bc\n")

    def test_local_owner_scope_cannot_end_before_view_use(self):
        self.reject("""
str_view view = "a"[:]
if read_int(stdin) > 0 {
    text = str(read_int(stdin))
    view = text[:]
}
print(view)
""", "cannot outlive its local source")
        self.output("""
str_view view = "a"[:]
if true {
    text = str(42)
    view = text[:]
    print(view)
}
""", "42\n")

    def test_static_anchor_extends_owner_through_view_use(self):
        self.source("""
text = read_line(stdin)
view = text[1:]
alias = view
print(alias)
""")
        self.assertEqual(self.command("run", stdin=b"abcdef\n").stdout, b"bcdef\n")
        self.assertEqual(self.command("run", stdin=b"a\n").stdout, b"\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"\n")
        listing = self.command("build", "--no-cache", "--asm").stdout
        self.assertIn(b"<rt_view_text_span>", listing)
        self.assertNotIn(b"<rt_view_text_owned_whole>", listing)
        self.assertNotIn(b"<rt_move_view_text_owned_whole>", listing)
        self.assertNotIn(b"<rt_copy_slice>", listing)
        self.assertLess(listing.index(b"<rt_print_text_span>"), min(listing.index(name) for name in self.native_text_symbols(b"<rt_drop_whole_text>") if name in listing))

    def test_split_slot_replacement_does_not_edit_the_view(self):
        self.output('''
s = "a,b"
parts = s.split(",")
parts[0] = "other"
print(parts.join("|"), s)
''', "other|b a,b\n")
