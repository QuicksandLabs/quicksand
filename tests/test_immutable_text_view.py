from support import CompilerCase


class ImmutableTextViews(CompilerCase):
    def test_view_mutation_requires_explicit_copy(self):
        for example in ('v[0] = 65', 'v += "!"', 'v *= 2'):
            self.reject(f's = "abc"\nv = s[:]\n{example}', "string views are immutable")
        self.reject('s = "abc"\nmutable(str) v = s[:]', "string views are immutable")
        self.reject('s = "abc"\nv = s[:]\nv = "x"', "reassignment changes a string view binding")
        self.output('s = "abc"\nv = s[:1]\nv = s[1:]\nprint(v)', "bc\n")
        self.output('''
s = "abc"
v = s[:]
mutable_copy = copy(v)
mutable_copy[0] = 65
mutable_copy += "!"
print(v, mutable_copy)
''', "abc Abc!\n")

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
