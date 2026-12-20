from support import CompilerCase


SHAPE = """
union Shape { Circle(int r); Rect(int w, int h); Empty() }
"""

MIXED = """
union Item { Number(int n); Text(str text) }
"""

ELEMENTS = """
union Data { Values(list(int) xs); Label(str name) }
"""

INNER = """
union Inner { A(int n); B(int m) }
"""

MERGED = INNER + """
union Outer { Off(); Wrap(Inner child) }
"""

SEPARATE = INNER + """
union Outer { Off(); separate Wrap(Inner child) }
"""


class PayloadPointers(CompilerCase):
    def test_direct_and_pointer_writes(self):
        self.output(SHAPE + """
increment(int *p) { *p += 1 }
s = Rect(4, 5)
match s {
    Rect(w, h) => {
        increment(&w)
        h += w
        print(w, h)
    }
    _ => {}
}
print(s)
""", "5 10\nRect(w=5, h=10)\n")

    def test_payload_of_generic_union(self):
        self.output("""
generic T
union Option { Some(T n); Nothing() }
generic T
increment(T *p) { *p += 1 }
u = Some(2)
match u { Some(n) => increment(&n) _ => {} }
print(u)
""", "Some(n=3)\n")

    def test_branch_selects_borrow(self):
        self.output(SHAPE + """
s = Circle(3)
x = 9
p = match s { Circle(n) => &n _ => &x }
*p += 4
print(*p, s, x)
""", "7 Circle(r=7) 9\n")

    def test_variant_change_after_last_use(self):
        self.output(SHAPE + """
s = Circle(3)
match s {
    Circle(n) => {
        p = &n
        print(*p)
        s = Rect(4, 5)
    }
    _ => {}
}
print(s)
""", "3\nRect(w=4, h=5)\n")

    def test_variant_change_invalidates_uses(self):
        for action in ("print(*p)", "*p=7", "print(n)", "n=7", "n+=1"):
            with self.subTest(action=action):
                self.reject(SHAPE + f"""
s = Circle(3)
match s {{
    Circle(n) => {{
        p = &n
        s = Rect(4, 5)
        {action}
    }}
    _ => {{}}
}}
""", "variant payload may have changed")

    def test_selected_borrow_depends_on_payload(self):
        self.reject(SHAPE + """
s = Circle(3)
x = 9
p = match s { Circle(n) => &n _ => &x }
s = Empty()
print(*p)
""", "variant payload may have changed")

    def test_loop_backedge_invalidates_payload(self):
        self.reject(SHAPE + """
s = Circle(3)
match s {
    Circle(n) => {
        p = &n
        for i in 0..2 { print(*p); s=Empty() }
    }
    _ => {}
}
""", "variant payload may have changed")

    def test_new_match_in_loop_reopens_payload(self):
        self.output(SHAPE + """
s = Circle(2)
for i in 0..3 {
    match s {
        Circle(n) => {
            p = &n
            *p += 1
            print(n)
            s = Circle(i)
        }
        _ => {}
    }
}
print(s)
""", "3\n1\n2\n3\nCircle(r=3)\n")

    def test_immutable_subject(self):
        self.reject(SHAPE + """
increment(int *p) { *p += 1 }
let s = Circle(3)
match s { Circle(n) => increment(&n) _ => {} }
""", "cannot convert const int * to int *")

    def test_guard_observes_immutable_subject(self):
        self.reject(SHAPE + """
increment(int *p) { *p += 1; return true }
s = Circle(3)
match s { Circle(n) if increment(&n) => print(n) _ => {} }
""", "cannot convert const int * to int *")

    def test_guard_rejects_alias_write(self):
        self.reject(SHAPE + """
increment(int *p) { *p += 1; return true }
s = Circle(3)
match s {
    Circle(n) => {
        p = &n
        match s { Circle(_) if increment(p) => {} _ => {} }
    }
    _ => {}
}
""", "immutable binding")

    def test_shared_payload_location(self):
        self.output(SHAPE + """
s = Rect(2, 3)
match s {
    Circle(n) | Rect(n, _) => { p=&n; *p+=3 }
    Empty() => {}
}
print(s)
""", "Rect(w=5, h=3)\n")

    def test_shared_payload_needs_common_storage(self):
        self.reject(SHAPE + """
s = Rect(2, 3)
match s {
    Circle(n) | Rect(_, n) => { p=&n; *p+=3 }
    Empty() => {}
}
""", "matching field offsets")

    def test_payload_with_managed_alternative(self):
        self.output(MIXED + """
u = Number(3)
match u {
    Number(x) => { p=&x; *p+=3; print(*p, x) }
    _ => {}
}
""", "6 6\n")

    def test_payload_borrow_in_record_field(self):
        self.output(MIXED + """
struct State { int id; Item now }
s = State(1, Number(2))
match s.now {
    Number(n) => { p=&n; s.id=3; *p+=1 }
    _ => {}
}
print(s)
""", "State(id=3, now=Number(n=3))\n")

    def test_replacing_parent_invalidates_borrow(self):
        self.reject(MIXED + """
struct State { int id; Item now }
s = State(1, Number(2))
match s.now {
    Number(n) => { p=&n; s=State(2, Text("hi")); print(*p) }
    _ => {}
}
""", "variant payload may have changed")

    def test_record_payload(self):
        self.output("""
struct Pair { int x; int y }
union Item { Pos(Pair pos); Name(str value) }
u = Pos(Pair(1, 2))
match u {
    Pos(pos) => {
        p = &pos
        p->x += 2
        pos.y = 6
        print(*p, pos)
    }
    _ => {}
}
print(u)
""", "Pair(x=3, y=6) Pair(x=3, y=6)\nPos(pos=Pair(x=3, y=6))\n")

    def test_list_payload(self):
        self.output(ELEMENTS + """
u = Values([3, 4])
match u {
    Values(xs) => {
        p = &xs[0]
        *p += 3
        print(*p, xs)
        xs.append(9)
    }
    _ => {}
}
print(u)
""", "6 [6, 4]\nValues(xs=[6, 4, 9])\n")

    def test_list_payload_invalidation(self):
        for action in ("xs.append(2)", 'u=Label("x")', "xs.clear()", "xs=[1]"):
            with self.subTest(action=action):
                self.reject(ELEMENTS + f"""
u = Values([3, 4])
match u {{
    Values(xs) => {{ p=&xs[0]; {action}; print(*p) }}
    _ => {{}}
}}
""", "may have")

    def test_readonly_union_pointer(self):
        self.output(INNER + """
read(const Inner *p) { return match *p { A(n)=>n B(m)=>m } }
u = A(3)
print(read(&u))
""", "3\n")

    def test_readonly_union_overlaps_live_payload(self):
        self.reject(INNER + """
read(const Inner *p, int *q) { *q=4; return *p }
u = A(3)
match u { A(n) => print(read(&u, &n)) _ => {} }
""", "cannot prove 'p' and 'q' disjoint")


class NestedPayloads(CompilerCase):
    def test_nested_leaf_mutation(self):
        for variants in (MERGED, SEPARATE):
            with self.subTest(variants=variants):
                self.output(variants + """
u = Wrap(B(7))
match u {
    Wrap(B(n)) => { p=&n; *p+=1; print(n) }
    _ => {}
}
print(u)
""", "8\nWrap(child=B(m=8))\n")

    def test_bound_inner_view(self):
        for variants in (MERGED, SEPARATE):
            with self.subTest(variants=variants):
                self.output(variants + """
u = Wrap(B(7))
match u {
    Wrap(k) => {
        print(k.tag())
        match k { B(n)=>{ p=&n; *p+=1 } _=>{} }
        match k { B(n)=>print(n) _=>{} }
        print(copy(k), copy(k).tag())
    }
    _ => {}
}
print(u)
""", "1\n8\nB(m=8) 1\nWrap(child=B(m=8))\n")

    def test_replacement_invalidates_nested_borrow(self):
        for variants, action in ((MERGED, "u=Off()"), (SEPARATE, "u=Off()"), (SEPARATE, "k=A(9)")):
            with self.subTest(variants=variants, action=action):
                self.reject(variants + f"""
u = Wrap(B(7))
match u {{
    Wrap(k) => {{
        match k {{ B(n)=>{{ p=&n; {action}; print(*p) }} _=>{{}} }}
    }}
    _ => {{}}
}}
""", "variant payload may have changed")

    def test_separate_inner_has_an_address(self):
        self.output(SEPARATE + """
read(const Inner *p) { return match *p { A(n)=>n B(m)=>m } }
u = Wrap(B(7))
match u { Wrap(k)=>print(read(&k)) _=>{} }
""", "7\n")

    def test_borrow_requires_separate_inner(self):
        self.reject(MERGED + """
read(const Inner *p) { return match *p { A(n)=>n B(m)=>m } }
u = Wrap(B(7))
match u { Wrap(k)=>print(read(&k)) _=>{} }
""", "merged union has no standalone address")

    def test_passing_inner_by_value(self):
        source = """
show(Inner x) { return x.tag() }
u = Wrap(B(7))
match u { Wrap(k)=>print(show(k)) _=>{} }
"""
        self.output(SEPARATE + source, "1\n")
        self.output(MERGED + source.replace("show(k)", "show(copy(k))"), "1\n")

    def test_no_hidden_copy(self):
        self.reject(MERGED + """
show(Inner x) { return x.tag() }
u = Wrap(B(7))
match u { Wrap(k)=>print(show(k)) _=>{} }
""", "merged union has no standalone storage")

    def test_invalid_separate(self):
        self.reject("union U { separate A(int x); B() }", "separate requires a single nested union")

    def test_tag_dispatch_in_merged_view(self):
        self.output("""
union Choice { A(int v); B(int v); C(int v); D(int v); E(int v); F(int v) }
union Container { Off(); Wrap(Choice child) }
u = Wrap(E(8))
match u {
    Wrap(k) => {
        match k {
            A(_) => print(1)
            B(_) => print(2)
            C(_) => print(3)
            D(_) => print(4)
            E(v) => { p=&v; *p+=2; print(v) }
            F(_) => print(6)
        }
    }
    _ => {}
}
print(u)
""", "10\nWrap(child=E(v=10))\n")
