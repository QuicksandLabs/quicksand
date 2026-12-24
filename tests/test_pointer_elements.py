import json

from support import CompilerCase


PAIR = """
struct Pair { int x; int y }
"""

INC = """
inc(int *p) { *p += 1; return *p }
"""

CHOOSE = """
int *choose(int *x, int *y, bool pick) {
    if pick { return x }
    return y
}
"""


class PointerElements(CompilerCase):
    def test_native_scalar_element_addresses_and_register_calls(self):
        self.source(INC + CHOOSE + """
n=read_int(stdin)
xs=[2,5,7]
p=&xs[n]
q=&xs[-1]
r=choose(p,q,n==1)
print(inc(r),*p,*q,p==q,p!=q,disjoint(p,q),xs)
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"1\n").stdout,
                             b"6 6 7 false true true [2, 6, 7]\n")
            self.assertEqual(self.command("run", "--target="+target, stdin=b"2\n").stdout,
                             b"8 8 8 true false false [2, 5, 8]\n")
            for index in (b"-1\n", b"3\n"):
                error = self.command("run", "--target="+target, stdin=index, status=1)
                self.assertIn(b"OutOfBounds", error.stderr)
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertNotIn(b"<rt_project_", asm)
            self.assertIn(b"<rt_new_unique_packed>", asm)
            self.assertNotIn(b"<rt_copy_packed>", asm)
            report = self.command("lower", "--target="+target).stdout
            self.assertIn(b"form native cell address", report)
            self.assertIn(b"store native cell", report)
            self.assertIn(b"1-word register arguments", report)
            self.assertIn(b"int panic inc", report)
            self.assertNotIn(b"int err panic inc", report)

    def test_native_fixed_array_cells_keep_actual_scalar_widths(self):
        self.source("""
set8(int8 *p, int8 v) { *p=v; return *p }
set16(uint16 *p, uint16 v) { *p=v; return *p }
set32(float *p, float v) { *p=v; return *p }
set64(double *p, double v) { *p=v; return *p }
setflag(bool *p, bool v) { *p=v; return *p }
n=read_int(stdin)
int8 a[2]=[-8,7]
uint16 b[2]=[63,65535]
float c[2]=[1.25,3.5]
double d[2]=[2.75,-8.5]
bool e[2]=[false,true]
print(set8(&a[n],(int8)-12),set16(&b[n],(uint16)60000),set32(&c[n],-2.25),set64(&d[n],-9.5),setflag(&e[n],true))
print(a[0],a[1],b[0],b[1],c[0],c[1],d[0],d[1],e[0],e[1])
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"0\n").stdout,
                             b"-12 60000 -2.25 -9.5 true\n-12 7 60000 65535 -2.25 3.5 -9.5 -8.5 true true\n")
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertNotIn(b"<rt_project_", asm)
            self.assertNotIn(b"<rt_array>", asm)
            report = self.command("lower", "--target="+target).stdout
            self.assertIn(b"form native cell address", report)

    def test_last_index_and_identity(self):
        self.output("""
xs = [2, 5, 7]
p = &xs[-1]
q = &xs[2]
*p += 1
print(p == q, p != &xs[0], *p, *q, xs)
value = 8
print(p == &value, &value != q, sizeof(p))
""", "true true 8 8 [2, 5, 8]\nfalse true 8\n")

    def test_index_captured_once(self):
        self.output("""
xs = [2, 5, 7]
i = 0
p = &xs[i]
i = 2
*p = xs[i]
print(*p, xs)
""", "7 [7, 5, 7]\n")

    def test_borrow_formation_checks_bounds(self):
        for source in (
            "list(int) xs=[]\np=&xs[0]",
            "xs=[1]\np=&xs[-2]",
            "xs=[1,2]\ni=-1\np=&xs[i]",
            "xs=[1,2]\np=&xs[2]",
            PAIR + "xs=[Pair(0,0)]\np=&xs[1].x",
        ):
            with self.subTest(source=source):
                self.fails(source + "\nprint(*p)", "OutOfBounds")

    def test_packed_scalars(self):
        self.output("""
list(bool) flags = [true, false]
list(int8) small = [-3, 5]
list(uint8) bytes = [255, 9]
xs = [2.5, 3.5]
*(&flags[1]) = !flags[1]
*(&small[0]) += 1
*(&bytes[-1]) *= 2
*(&xs[1]) *= 2.0
print(flags, small, bytes, xs)
""", "[true, true] [-2, 5] [255, 18] [2.5, 7.0]\n")

    def test_alias_survives_copy_on_write(self):
        self.output(INC + """
xs = [1, 2]
p = &xs[0]
q = &xs[0]
old = xs[:]
xs[1] = 7
*q = 8
print(inc(p), *q, xs, old)
old = xs[:]
print(inc(q), *p, xs, old)
""", "9 9 [9, 7] [1, 2]\n10 10 [10, 7] [9, 7]\n")
        for target in ("v1", "v3"):
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertEqual(asm.count(b"<rt_snapshot_unique_span>"), 2)
            for legacy in (b"<rt_project_", b"<rt_view_packed>", b"<rt_copy_packed>", b"<rt_set_packed>"):
                self.assertNotIn(legacy, asm)
            report = self.command("lower", "--target="+target).stdout
            self.assertIn(b"16-byte statically selected independent scalar snapshot", report)
            self.assertIn(b"native indexed store, statically unique owner", report)

    def test_read_only_local_slice_borrows_without_runtime_ownership(self):
        self.source("""
noinline read(int *p) { return *p }
n=read_int(stdin)
xs=[1,2,3,4]
p=&xs[1]
v=xs[n:]
print(read(p),v)
print(xs[0])
""")
        for target in ("v1", "v3"):
            for stdin, expected in ((b"1\n", b"2 [2, 3, 4]\n1\n"),
                                    (b"9\n", b"2 []\n1\n")):
                self.assertEqual(self.command("run", "--target="+target, stdin=stdin).stdout, expected)
            self.assertIn(b"OutOfBounds", self.command("run", "--target="+target,
                                                       stdin=b"-1\n", status=1).stderr)
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertIn(b"<rt_view_borrowed_words>", asm)
            for legacy in (b"<rt_snapshot_unique_span>", b"<rt_project_", b"<rt_view_packed>", b"<rt_copy_packed>"):
                self.assertNotIn(legacy, asm)
            report = self.command("lower", "--target="+target).stdout
            self.assertIn(b"16-byte statically selected borrowed scalar snapshot", report)

    def test_native_snapshot_copy_for_mutation_and_owner_end(self):
        for source, expected in (
            ("""noinline read(int *p) { return *p }
xs=[1,2,3]
p=&xs[1]
v=xs[1:]
v[0]=7
print(read(p),v,xs)
""", b"2 [7, 3] [1, 2, 3]\n"),
            ("""noinline read(int *p) { return *p }
xs=[1,2,3]
p=&xs[1]
v=xs[:]
print(read(p))
print(v)
""", b"2\n[1, 2, 3]\n"),
        ):
            self.source(source)
            self.assertEqual(self.command("run").stdout, expected)
            asm = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"<rt_snapshot_unique_span>", asm)
            self.assertNotIn(b"<rt_project_", asm)

    def test_element_pointer_and_snapshot_across_loop(self):
        self.source("""
n=read_int(stdin)
xs=[1,2,3]
p=&xs[0]
int64 total=0
for i in 0..n {
    v=xs[:]
    *p=i
    total+=(int64)v[0]
}
print(total,*p,xs)
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"4\n").stdout,
                             b"7 4 [4, 2, 3]\n")
            asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
            self.assertIn(b"<rt_snapshot_unique_span>", asm)
            self.assertNotIn(b"<rt_project_", asm)
            self.assertNotIn(b"<rt_view_packed>", asm)

    def test_sort_reverse_keep_logical_position(self):
        self.output("""
xs = [3, 2, 1]
p = &xs[0]
xs.sort()
print(*p)
xs.reverse()
print(*p)
""", "1\n3\n")

    def test_indirect_group_choice(self):
        self.output(CHOOSE + """
xs = [2, 5, 7]
p = &xs[0]
q = &xs[-1]
r = q if xs[0] > 0 else p
*r += 4
s = choose(p, q, true)
*s = *r
print(xs)
""", "[11, 5, 11]\n")

    def test_reject_invalidating_one_of_possible_groups(self):
        self.reject(CHOOSE + """
xs = [2, 5]
ys = [1, 3]
p = choose(&xs[0], &ys[1], true)
ys.append(7)
print(*p)
""", "borrowed element may have moved")

    def test_assignment_and_resize_invalidations(self):
        for action in (
            "xs = [3, 7]", "xs.append(1)", "xs.extend([4])", "xs.clear()",
            "xs.insert(1, 3)", "xs.remove(1)", "_ = xs.pop()",
            "if xs[0] == 9 { xs.append(5) }",
        ):
            with self.subTest(action=action):
                self.reject(f"xs=[1,2]\np=&xs[0]\n{action}\nprint(*p)", "borrowed element may have moved")

    def test_borrow_lifetime_crosses_backedge(self):
        self.reject("""
xs = [2]
p = &xs[0]
for i in 0..3 { print(*p); xs.append(i) }
""", "borrowed element may have moved")

    def test_borrow_ends_at_last_use(self):
        self.output("""
xs = [2]
for i in 0..2 { p=&xs[0]; print(*p); xs.append(i) }
print(xs)
""", "2\n2\n2\n[2, 0, 1, 2]\n")

    def test_structural_owner_moves(self):
        for action in ("a.players.append(7)", "a.players=[1,2]", "a=Team(0,[6])"):
            with self.subTest(action=action):
                self.reject(f"""
struct Team {{ int score; list(int) players }}
a=Team(1,[2,3])
p=&a.players[0]
{action}
print(*p)
""", "borrowed element may have moved")

    def test_parent_and_child_owners(self):
        self.output("""
struct Team { int score; list(int) players }
a = Team(1, [2, 3])
p = &a.players[0]
q = &a.score
*q += 1
*p = 6
a.players.append(7)
*q += 1
print(a)
""", "Team(score=3, players=[6, 3, 7])\n")

    def test_row_layouts_and_returned_leaf(self):
        for layout in ("aos", "soa", "aosoa(4)", "aosoa(simd)"):
            with self.subTest(layout=layout):
                self.output(PAIR + INC + f"""
int *pass(int *p) {{ return p }}
{layout} xs = [Pair(2, 3), Pair(4, 5)]
a = &xs[1].x
b = &xs[1].y
c = pass(b)
old = xs[:]
*c = 6
*a += *b
print(c == b, c == a, xs[1], old)
xs[1] = xs[0]
print(inc(c), xs)
""", "true false Pair(x=10, y=6) [Pair(x=2, y=3), Pair(x=4, y=5)]\n"
     "4 [Pair(x=2, y=3), Pair(x=2, y=4)]\n")

    def test_native_plain_row_field_addresses(self):
        for layout in ("aos", "soa", "aosoa(4)", "aosoa(simd)"):
            with self.subTest(layout=layout):
                self.source("""
struct Inner { int x; int y; int z }
struct Outer { int8 id; Inner pos; uint16 checksum }
noinline int *pass(int *p) { return p }
""" + INC + f"""
n=read_int(stdin)
{layout} xs=[Outer(1,Inner(2,3,4),6),Outer(7,Inner(8,9,10),11)]
p=pass(&xs[n].pos.y)
q=&xs[-1].pos.x
r=&xs[n].pos.y
print(inc(p),*q,p==r,p==q,disjoint(p,q),xs)
""")
                for target in ("v1", "v3"):
                    self.assertEqual(self.command("run", "--target="+target, stdin=b"1\n").stdout,
                        b"10 8 true false true [Outer(id=1, pos=Inner(x=2, y=3, z=4), checksum=6), "
                        b"Outer(id=7, pos=Inner(x=8, y=10, z=10), checksum=11)]\n")
                    for index in (b"-1\n", b"2\n"):
                        self.assertIn(b"OutOfBounds", self.command("run", "--target="+target,
                                      stdin=index, status=1).stderr)
                    asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
                    self.assertNotIn(b"<rt_project_", asm)
                    report = self.command("lower", "--target="+target).stdout
                    self.assertIn(b"form native cell address", report)
                    self.assertIn(b"store native cell", report)
                    self.assertIn(b"1-word register arguments", report)

    def test_native_plain_row_owner_growth_and_reversal(self):
        for layout in ("aos", "soa", "aosoa(4)", "aosoa(simd)"):
            with self.subTest(layout=layout):
                self.source("""
struct Row { int x; int y; uint16 z }
""" + INC + f"""
n=read_int(stdin)
{layout} xs=[Row(1,2,3),Row(4,5,6)]
for i in 1..n {{ xs.append(Row(i,i*2,(uint16)i)) }}
p=&xs[-1].y
xs[-1].z=8
print(inc(p),xs[-1].y,xs[-1].z,xs.len())
xs.reverse()
print(*p,xs[0].x,xs[0].y,xs[0].z)
""")
                for target in ("v1", "v3"):
                    self.assertEqual(self.command("run", "--target="+target, stdin=b"9000\n").stdout,
                                     b"18001 18001 8 9002\n2 9000 18001 8\n")
                    asm = self.command("build", "--asm", "--no-cache", "--target="+target).stdout
                    for helper in (b"<rt_new_unique_rows>", b"<rt_push_unique_rows>", b"<rt_reverse_unique_rows>"):
                        self.assertIn(helper, asm)
                    for legacy in (b"<rt_rows_", b"<rt_project_", b"<rt_copy_packed>"):
                        self.assertNotIn(legacy, asm)
                    report = self.command("lower", "--target="+target).stdout
                    self.assertIn(b"16-byte statically owned row list, no managed prefix", report)
                    self.assertIn(b"native indexed field store, statically unique row owner", report)

    def test_pointer_representation_follows_only_pointer_carrying_call_edges(self):
        source = """
noinline inc(int *p) { *p+=1; return *p }
noinline dec(int *p) { *p-=1; return *p }
noinline int *forward(int *p) { return p }
noinline raw(int n) {
    xs=[n,n+1]
    p=forward(&xs[0])
    result=inc(p)
    return result+xs[1]
}
noinline legacy(list(int) ys) {
    p=&ys[0]
    return dec(p)
}
xs=[10,20]
print(legacy(xs),raw(6),xs)
"""
        self.source(source)
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,b"9 14 [10, 20]\n")
            lower=self.command("lower","--target="+target).stdout.decode()
            self.assertIn("form native cell address",lower)
            self.assertIn("load native cell",lower)
            self.assertIn("borrow indexed storage",lower)
            self.assertIn("read borrowed element",lower)
        # Forwarding the same projected pointer through a shared callee
        # couples the component: mixing raw and descriptor ABI is invalid.
        shared=source.replace("return dec(p)","return inc(forward(p))").replace(
            "noinline dec(int *p) { *p-=1; return *p }\n","")
        self.source(shared)
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,b"11 14 [10, 20]\n")
            self.assertNotIn(b"form native cell address",self.command("lower","--target="+target).stdout)

    def test_native_whole_row_pointer_uses_physical_offsets(self):
        self.source("""
reorder struct _Row { int8 small; int64 big; uint16 tail }
noinline int8 *first(_Row *p) { return &p->small }
noinline uint16 *last(_Row *p) { return &p->tail }
noinline update(_Row *p) {
    p->small += (int8)3
    p->big += 1000
    p->tail += (uint16)7
    return *p
}
noinline bool separate(_Row *a, uint16 *b) { return disjoint(a,b) }
n=read_int(stdin)
aos xs=[_Row(1,200,3),_Row(4,500,6)]
p=&xs[n]
q=first(p)
r=last(p)
b=&xs[1].tail
print(update(p),q==&xs[n].small,r==&xs[n].tail,separate(p,r),separate(p,b),*q,*r)
*p=_Row(7,800,9)
print(xs[0],xs[1])
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"0\n").stdout,
                b"_Row(small=4, big=1200, tail=10) true true false true 4 10\n"
                b"_Row(small=7, big=800, tail=9) _Row(small=4, big=500, tail=6)\n")
            self.assertEqual(self.command("run", "--target="+target, stdin=b"1\n").stdout,
                b"_Row(small=7, big=1500, tail=13) true true false false 7 13\n"
                b"_Row(small=1, big=200, tail=3) _Row(small=7, big=800, tail=9)\n")
            listing=self.command("build","--asm","--no-cache","--target="+target).stdout
            self.assertNotIn(b"<rt_project_",listing)
            self.assertIn(b"<rt_new_unique_rows>",listing)

    def test_native_projected_record_pointer_in_contiguous_column(self):
        for layout in ("aos","soa","aosoa(4)","aosoa(simd)"):
            with self.subTest(layout=layout):
                self.source("""
reorder struct _Inner { int8 small; int64 big; uint16 tail }
struct Mid { uint16 prefix; _Inner inner }
struct Outer { bool flag; Mid mid; int32 end }
noinline _Inner *inner(Mid *p) { return &p->inner }
noinline int8 *first(_Inner *p) { return &p->small }
noinline update(_Inner *p) {
    p->small += (int8)5
    p->big += 10
    p->tail += (uint16)2
    return *p
}
noinline bool separate(Mid *a, _Inner *b) { return disjoint(a,b) }
""" + f"""
n=read_int(stdin)
{layout} xs=[Outer(true,Mid(2,_Inner(3,4,5)),6),Outer(false,Mid(7,_Inner(8,9,10)),11)]
mid=&xs[n].mid
p=inner(mid)
q=&xs[n].mid.inner
r=first(p)
other=&xs[1].mid.inner
print(update(p),p==q,r==&xs[n].mid.inner.small,separate(mid,p),separate(mid,other),*r)
*p=_Inner(12,13,14)
print(xs[0].mid.inner,xs[1].mid.inner)
""")
                for target in ("v1","v3"):
                    self.assertEqual(self.command("run","--target="+target,stdin=b"0\n").stdout,
                        b"_Inner(small=8, big=14, tail=7) true true false true 8\n"
                        b"_Inner(small=12, big=13, tail=14) _Inner(small=8, big=9, tail=10)\n")
                    self.assertEqual(self.command("run","--target="+target,stdin=b"1\n").stdout,
                        b"_Inner(small=13, big=19, tail=12) true true false false 13\n"
                        b"_Inner(small=3, big=4, tail=5) _Inner(small=12, big=13, tail=14)\n")
                    listing=self.command("build","--asm","--no-cache","--target="+target).stdout
                    self.assertNotIn(b"<rt_project_",listing)
                    self.assertIn(b"<rt_new_unique_rows>",listing)

    def test_whole_row_and_returned_leaf(self):
        for layout in ("", "aos"):
            with self.subTest(layout=layout):
                self.output(PAIR + f"""
int *part(Pair *p) {{ return &p->y }}
adjust(Pair *p) {{ p->x += p->y }}
{layout} xs = [Pair(2, 3), Pair(4, 5)]
a = &xs[1]
b = &xs[1].y
c = part(a)
old = xs[:]
*c = 6
adjust(a)
print(c == b, c == &a->y, *a, old)
*a = xs[0]
print(*c, xs)
""", "true true Pair(x=10, y=6) [Pair(x=2, y=3), Pair(x=4, y=5)]\n"
     "3 [Pair(x=2, y=3), Pair(x=2, y=3)]\n")

    def test_whole_split_row(self):
        for layout in ("soa", "aosoa(1)", "aosoa(4)", "aosoa(simd)"):
            with self.subTest(layout=layout):
                self.reject(PAIR + f"""
{layout} xs = [Pair(2, 3)]
p = &xs[0]
print(*p)
""", "cannot borrow a whole split row")

    def test_whole_split_row_through_aliases(self):
        for statement in (
            "ys = xs",
            "ys = xs[:]",
            "ys = copy(xs)",
            "ys = [Pair(3,4)]\nif ys[0].x==3 { ys=xs }",
            "ys = [Pair(3,4)]\nfor i in 0..1 { print(*(&ys[0])); ys=xs }",
        ):
            with self.subTest(statement=statement):
                self.reject(PAIR + f"""
soa xs = [Pair(2, 3)]
{statement}
print(*(&ys[0]))
""", "cannot borrow a whole split row")

    def test_aos_gather_for_contiguous_borrow(self):
        self.output(PAIR + """
soa xs = [Pair(2,3)]
aos ys = xs
p = &ys[0]
p->x += p->y
print(*p, xs)
""", "Pair(x=5, y=3) [Pair(x=2, y=3)]\n")

    def test_projected_nested_row(self):
        self.output(PAIR + """
struct Outer { int id; Pair pos; int z }
update(Pair *p) { p->y += p->x }
soa xs = [Outer(1, Pair(3, 4), 5)]
p = &xs[0].pos
update(p)
p->y += 2
print(*p, xs)
""", "Pair(x=3, y=9) [Outer(id=1, pos=Pair(x=3, y=9), z=5)]\n")

    def test_managed_row_sibling(self):
        self.output("""
struct Row { str text; int a }
soa xs = [Row("a", 1), Row("b", 2)]
p = &xs[0].a
xs[1].text = "c"
*p += 7
print(*p, xs)
""", "8 [Row(text=a, a=8), Row(text=c, a=2)]\n")

    def test_row_resize(self):
        self.reject(PAIR + """
xs = [Pair(1,2)]
p = &xs[0].x
xs.append(Pair(2,3))
print(*p)
""", "borrowed element may have moved")

    def test_row_repeated_update(self):
        self.output(PAIR + """
update(Pair *p) { *p = Pair(9, 8) }
xs = [Pair(2, 3)]
old = xs[:]
update(&xs[0])
print(xs, old)
""", "[Pair(x=9, y=8)] [Pair(x=2, y=3)]\n")

    def test_projected_return_keeps_group(self):
        self.reject(PAIR + """
int *part(Pair *p) { return &p->y }
xs = [Pair(1, 2)]
p = part(&xs[0])
xs.clear()
print(*p)
""", "borrowed element may have moved")

    def test_mixed_instance_identity(self):
        source = INC + """
x = 3
xs = [2, 5]
print(inc(&x), inc(&xs[1]), x, xs)
"""
        self.output(source, "4 6 4 [2, 6]\n")
        query = "select key from instances where function='inc'"
        keys = json.loads(self.command("query", "--format=json", query).stdout)
        self.assertEqual(len({row["key"] for row in keys}), 2)
        self.assertEqual(keys, json.loads(self.command("query", "--format=json", query).stdout))
        self.assertEqual(self.command("run", "--no-cache").stdout, b"4 6 4 [2, 6]\n")

    def test_fixed_arrays(self):
        self.output(PAIR + """
int xs[3] = [2, 4, 6]
Pair rows[2] = [Pair(1, 3), Pair(5, 7)]
p = &xs[1]
q = &rows[-1]
*p = 7
q->x += 3
print(xs, *p, rows, *q)
""", "[2, 7, 6] 7 [Pair(x=1, y=3), Pair(x=8, y=7)] Pair(x=8, y=7)\n")

    def test_worker_local_array(self):
        self.output("""
#import <thread>
work(n) { int xs[2]=[3, 4]; p=&xs[n]; *p+=1; return xs }
h = thread.start(work, 1)
print(join(h))
""", "[3, 5]\n")

    def test_worker_borrow_escape(self):
        self.reject("""
#import <thread>
read(int *p) { return *p }
xs = [1, 2]
h = thread.start(read, &xs[1])
print(join(h))
""", "borrowed pointer cannot escape")

    def test_inline_call(self):
        self.output("""
inline advance(int *p) { *p += 1; return *p }
xs = [2, 4]
p = &xs[1]
print(advance(p), *p, advance(&xs[0]), xs)
""", "5 5 3 [3, 5]\n")

    def test_local_collection_escape(self):
        self.reject("""
int *first() { xs=[1,2]; return &xs[0] }
print(*first())
""", "cannot return a pointer into local value")

    def test_moved_collection_alias(self):
        self.reject("""
xs = [1, 2]
p = &xs[0]
ys = xs
ys[0] += 1
print(*p)
""", "use of moved value")
