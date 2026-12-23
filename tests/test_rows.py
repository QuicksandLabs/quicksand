import random
from support import CompilerCase


LAYOUTS = ("aos", "soa", "aosoa(1)", "aosoa(8)", "aosoa(simd)", "aosoa(line)")
POINT = "dataclass Point { int x; int y }\n"


class RecordLists(CompilerCase):
    def test_machine_field_access_across_targets(self):
        source = """
dataclass Cell {
    int8 a; uint8 b; int16 c; uint16 d; int e; uint32 f; int64 g; uint64 h
    float i; double j; bool k
}
LAYOUT xs = [Cell(-3, 255, -15000, 50000, -200000, 4000000000, -9, 9, 3.25, 0.25, true) for p in 1..513]
other = xs[1:]
for v in xs {
    v.a--
    v.b--
    v.c += 1
    v.d += 1
    v.e--
    v.f--
    v.g--
    v.h++
    v.i += 0.5
    v.j += 1.5
    v.k = !v.k
}
print(xs[-1].a, xs[-1].b, xs[-1].c, xs[-1].d, xs[-1].e, xs[-1].f, xs[-1].g, xs[-1].h, xs[-1].i, xs[-1].j, xs[-1].k)
print(other[0].a, other[-1].k, xs[256])
"""
        expected = ("-4 254 -14999 50001 -200001 3999999999 -10 10 3.75 1.75 false\n"
                    "-3 true Cell(a=-4, b=254, c=-14999, d=50001, e=-200001, f=3999999999, "
                    "g=-10, h=10, i=3.75, j=1.75, k=false)\n")
        for layout in ("aos", "soa", "aosoa(8)", "aosoa(256)"):
            with self.subTest(layout=layout):
                self.source(source.replace("LAYOUT", layout))
                lower = self.command("lower").stdout
                self.assertEqual(lower.count(b"indexed field store"), 11)
                self.assertEqual(lower.count(b"indexed field load"), 24)
                self.assertIn(b"read plain aggregate through native scalar row packet", lower)
                self.assertIn(b"independent native row snapshot", lower)
                self.assertNotIn(b"rt_rows_get", lower)
                for target in ("v1", "v2", "v3"):
                    result = self.command("run", "--target=" + target)
                    self.assertEqual(result.stdout.decode(), expected)

    def test_reordered_struct_move_copy_and_nested_storage(self):
        source = """
reorder struct _Small { int8 tag; int64 total; int8 status }
dataclass Cell { _Small data; bool active }
LAYOUT rows = [_Small(1, 111, 9), _Small(2, 222, 8)]
rows.insert(1, _Small(3, 333, 7))
rows.reverse()
source = rows[1:]
other = copy(source)
print(other[0].tag, other[1].total, rows.pop().status)
rows[0].tag++
print(rows[0], source[0])
LAYOUT wrapper = [Cell(_Small(4, 888, 2), true)]
wrapper[0].data.status++
print(wrapper[0])
"""
        expected = ("3 111 9\n_Small(tag=3, total=222, status=8) _Small(tag=3, total=333, status=7)\n"
                    "Cell(data=_Small(tag=4, total=888, status=3), active=true)\n")
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)

    def test_reassignment_preserves_explicit_layout(self):
        self.output("""
dataclass Point { int x; int y }
soa xs = [Point(1,2)]
print(xs[0].x)
xs = [Point(i,2*i) for i in 1..10]
print(xs[-1].x)
aosoa(4) ys = [Point(9,4)]
xs = ys
xs[0].x++
print(ys[0].x,xs[0].x)
""", "1\n10\n9 10\n")
        self.assertEqual(self.command("layout").stdout.count(b"soa   8 bytes per row"), 3)

    def test_layout_reports_capacity_offsets_and_target_width(self):
        self.source("""
dataclass Entry { int8 a; int b; int8 c }
aos rows = [Entry(1,2,3)]
soa columns = rows
aosoa(simd) vectors = rows
aosoa(line) lines = rows
print(vectors[0], columns[0], lines[0])
""")
        for target, lanes in [("v1", 4), ("v2", 4), ("v3", 8), ("v4", 16)]:
            with self.subTest(target=target):
                report = self.command("layout", "--target=" + target).stdout.decode()
                self.assertIn("aos   stride 12", report)
                self.assertIn("soa   6 bytes per row   capacity multiple 4", report)
                self.assertIn("b int   offset 1 * capacity   stride 4", report)
                self.assertIn(f"aosoa({lanes})   block stride {lanes * 6}", report)
                self.assertIn(f"b int   offset {lanes}   stride 4", report)
                self.assertIn("aosoa(16)   block stride 96", report)

    def test_layout_hints_report_used_fields_without_changing_layout(self):
        prefix = "dataclass P { int x; int y; int z; int w }\n"
        body = "ps = [P(i, 2*i, 3, 4) for i in 1..3]\nfor p in ps { p.y += p.x"
        self.source(prefix + body + " }")
        report = self.command("hints", "mem").stdout
        self.assertIn(b"list(P) loop uses only x, y, consider soa or aosoa(simd)", report)
        self.assertIn(b"aos   stride 16", self.command("layout").stdout)
        for source in ["soa " + body + " }", "aosoa(8) " + body + " }",
                       body + "; print(p) }", body + "; print(p.z, p.w) }"]:
            self.source(prefix + source)
            self.assertNotIn(b"consider soa", self.command("hints", "mem").stdout)

    def test_particle_example(self):
        self.output("""
dataclass Particle {
    double x
    double y
    double vx
    double vy
    int id
}
soa particles = []
aosoa(8) cells = []
particles.append(Particle(0.0, 0.0, 1.0, 2.0, 7))
dt = 2.0
for p in particles {
    p.x += p.vx * dt
    p.y += p.vy * dt
}
cells.append(particles[0])
print(cells[0], cells == particles)
""", "Particle(x=2.0, y=4.0, vx=1.0, vy=2.0, id=7) true\n")

    def test_declarations_and_class_defaults(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(f"""
{layout} dataclass Item {{ int x; int y }}
source = [Item(1, 4), Item(2, 5)]
soa selected = source
aos contiguous = selected[:]
selected[0].x++
print(source[0].x, selected[0].x, contiguous[0].y, source[:] == contiguous)
""", '1 2 4 true\n')

    def test_typed_empty_list_and_implicit_loop_inference(self):
        self.output(POINT + """
aosoa(4) list(Point) xs = []
soa ys = []
for i in 0..99 {
    xs.append(Point(i, 2*i))
    ys.append(Point(i, 2*i))
}
print(xs == ys, xs.len(), ys[-1])
""", "true 100 Point(x=99, y=198)\n")

    def test_positional_tuple_projections_and_swap(self):
        self.output("""
soa xs = [(1, 2), (3, 4)]
for x, y in xs { x, y = y, x }
xs[0].1 += xs[1].0
print(xs, [a + b for a, b in xs])
""", "[(2, 5), (4, 3)] [7, 7]\n")

    def test_named_tuple_projections_and_discard(self):
        self.output("""
aosoa(line) xs = [(a=1,b=2,c=9), (a=3,b=4,c=10)]
for x, _, z in xs { x += z }
print(xs)
print([(x,y) for y,x,_ in xs])
print({k:v for k,_,v in xs})
""", "[(a=10, b=2, c=9), (a=13, b=4, c=10)]\n[(2, 10), (4, 13)]\n{10: 9, 13: 10}\n")

    def test_empty_tuple_list_infers_from_append(self):
        self.output("""
soa xs = []
for i in 1..4 { xs.append((i, "a")) }
print(xs)
""", "[(1, a), (2, a), (3, a), (4, a)]\n")

    def test_index_evaluated_once_before_operand(self):
        self.output(POINT + """
where() { print("index"); return 0 }
amount() { print("value"); return 8 }
soa xs = [Point(1, 2)]
xs[where()].x += amount()
print(xs[0].x)
""", "index\nvalue\n9\n")

    def test_out_of_range_store_stops_before_operand(self):
        self.source(POINT + """
amount() { print("value"); return 8 }
aosoa(2) xs = [Point(1, 2)]
xs[3].x = amount()
print("late")
""")
        result = self.command("run", status=1)
        self.assertIn(b"OutOfBounds", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_reverse_insert_remove_pop_and_duplicate(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(POINT + layout + """ xs = [Point(1, 2), Point(3, 4)]
xs.insert(1, Point(5, 6))
xs.extend(xs)
xs.reverse()
print(xs.pop(), xs.remove(-1), xs.pop(0), xs)
xs.clear()
xs.append(Point(7, 8))
print(xs)
""", "Point(x=1, y=2) Point(x=5, y=6) Point(x=3, y=4) "
                     "[Point(x=5, y=6), Point(x=1, y=2), Point(x=3, y=4)]\n[Point(x=7, y=8)]\n")

    def test_gather_scatter_and_copy(self):
        self.output(POINT + """
soa xs = [Point(1, 2), Point(3, 4)]
copy_xs = copy(xs)
p = xs[0]
p.y = 17
print(xs[0].y)
xs[1] = p
for x in copy_xs { x = Point(x.x + 100, x.y) }
print(xs, copy_xs)
""", "2\n[Point(x=1, y=2), Point(x=1, y=17)] [Point(x=101, y=2), Point(x=103, y=4)]\n")

    def test_tuple_writes_project_only_modified_columns(self):
        source = """
struct P { int x; int y; int id }
LAYOUT xs = [P(2,4,7), P(1,8,3)]
for p in xs { p.x, p.y = p.y, p.x }
i = 0
xs[i].x, xs[i].y = xs[i].y, xs[i].x
xs[0].x, xs[1].y = xs[1].y, xs[0].x
print(xs[0].x, xs[0].y, xs[1].x, xs[1].y)
"""
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), "1 4 8 2\n")
                report = self.command("lower").stdout
                self.assertEqual(report.count(b"native indexed field store, statically unique row owner"), 6)
                self.assertNotIn(b"rt_rows_get", report)
                self.assertNotIn(b"copy on write", report)

    def test_native_plain_row_slice_snapshot_keeps_layout_and_source(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(f"""
struct Row {{ int x; double y }}
n=read_int(stdin)
{layout} xs=[Row(1,2.5),Row(3,4.5),Row(5,6.5)]
ys=xs[n:]
xs[1].x=99
ys[0].y=17.25
print(ys[0],ys[-1],xs[1],xs.len(),ys.len())
""")
                for target in ("v1", "v3"):
                    self.assertEqual(self.command("run", "--target="+target, stdin=b"1\n").stdout,
                        b"Row(x=3, y=17.25) Row(x=5, y=6.5) Row(x=99, y=4.5) 3 2\n")
                    self.assertIn(b"OutOfBounds",self.command("run", "--target="+target, stdin=b"-1\n",status=1).stderr)
                    asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                    self.assertIn(b"<rt_snapshot_unique_rows>", asm)
                    self.assertNotIn(b"<rt_rows_", asm)
                    self.assertNotIn(b"<rt_view>", asm)
                    self.assertIn(b"independent native row snapshot, source layout preserved", self.command("lower","--target="+target).stdout)

    def test_native_read_only_row_slice_borrows_without_copy(self):
        source="""
struct Row { uint8 id; double v; int x }
n=read_int(stdin)
LAYOUT xs=[Row((uint8)(i&255),(double)i+0.25,i) for i in 0..1000]
ys=xs[n:-1]
print(ys[0],ys[-1],ys[0].id,ys[-1].x,ys.len(),xs[-1].x)
"""
        for layout in (*LAYOUTS, "aosoa(256)"):
            with self.subTest(layout=layout):
                self.source(source.replace("LAYOUT",layout))
                for target in ("v1", "v3"):
                    self.assertEqual(self.command("run","--target="+target,stdin=b"299\n").stdout,
                        b"Row(id=43, v=299.25, x=299) Row(id=231, v=999.25, x=999) 43 999 701 1000\n")
                    asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                    aos = layout in ("aos","aosoa(1)")
                    for helper in ((b"<rt_view_unique_aos_rows>",b"<rt_read_aos_row_span>") if aos else
                                   (b"<rt_view_anchored_rows>",b"<rt_read_anchored_row>")):
                        self.assertIn(helper,asm)
                    self.assertNotIn(b"<rt_snapshot_unique_rows>",asm)
                    self.assertNotIn(b"<rt_rows_",asm)

    def test_native_nested_row_slices_track_original_source_and_alias_generations(self):
        for layout in (*LAYOUTS,"aosoa(256)"):
            with self.subTest(layout=layout):
                prefix=f"""
struct Row {{ int x; double y }}
n=read_int(stdin)
{layout} xs=[Row(i,(double)i+0.25) for i in 0..12]
a=xs[n:]
b=a[1:-1]
"""
                self.source(prefix+"print(b[0],b[-1],b.len(),a.len(),xs[-1])")
                self.assertEqual(self.command("run",stdin=b"4\n").stdout,
                                 b"Row(x=5, y=5.25) Row(x=11, y=11.25) 7 9 Row(x=12, y=12.25)\n")
                aos=layout in ("aos","aosoa(1)")
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"<rt_subview_aos_rows>" if aos else b"<rt_subview_anchored_rows>",listing)
                self.assertNotIn(b"<rt_snapshot_unique_rows>",listing)
                self.source(prefix+"""
xs[n+1].x=99
print(b[0],b[-1],b.len(),xs[n+1])
""")
                self.assertEqual(self.command("run",stdin=b"4\n").stdout,
                                 b"Row(x=5, y=5.25) Row(x=11, y=11.25) 7 Row(x=99, y=5.25)\n")
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertIn(b"<rt_snapshot_aos_row_span>" if aos else b"<rt_snapshot_anchored_rows>", listing)
                self.assertNotIn(b"<rt_rows_",listing)
                # The first alias dies before a source mutation, but its
                # second alias remains live and must preserve the snapshot.
                self.source(f"""
struct Row {{ int x; int y }}
n=read_int(stdin)
{layout} xs=[Row(1,2),Row(3,4),Row(5,6)]
ys=xs[n:]
z=ys
print(ys[0].x)
xs[1].x=99
print(z[0],xs[1])
""")
                self.assertEqual(self.command("run",stdin=b"1\n").stdout,
                                 b"3\nRow(x=3, y=4) Row(x=99, y=4)\n")
                self.assertIn(b"<rt_snapshot_unique_rows>", self.command("build","--asm","--no-cache").stdout)

    def test_native_row_slice_extends_owner_at_last_direct_use(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(f"""
struct Row {{ int x; int y }}
n=read_int(stdin)
{layout} xs=[Row(1,2),Row(3,4),Row(5,6)]
ys=xs[n:]
print(ys)
""")
                self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"[Row(x=3, y=4), Row(x=5, y=6)]\n")
                listing=self.command("build","--asm","--no-cache").stdout
                self.assertNotIn(b"<rt_snapshot_unique_rows>",listing)
                self.assertIn(b"<rt_view_unique_aos_rows>" if layout in ("aos","aosoa(1)") else b"<rt_view_anchored_rows>",listing)
                self.assertNotIn(b"<rt_rows_",listing)
        source="""
struct Row { int x; int y }
noinline work(int n) heap(32, static) {
    aos xs=[Row(1,2),Row(3,4)]
    ys=xs[n:]
    return ys[0].x
}
print(work(1))
"""
        self.output(source,"3\n")
        report=self.command("lower").stdout
        self.assertIn(b"native AoS row slice pointer and length",report)
        self.assertNotIn(b"static element width",report)
        self.assertIn(b"heap: at most 32 bytes",self.command("bounds").stdout)
        (self.work / "main").unlink(missing_ok=True)
        self.reject(source.replace("heap(32,","heap(31,"),"exceeds heap")

    def test_native_row_snapshot_is_charged_at_formation(self):
        source="""
struct Row { int x; int y }
noinline work(int i) heap(48) {
    aos xs=[Row(1,2),Row(3,4)]
    ys=xs[:]
    if i>0 { xs[0].x=9 }
    return ys[0].x+xs[0].x
}
print(work(1))
"""
        self.source(source)
        self.assertEqual(self.command("run",status=1).stderr,b"err at line 5: OutOfMemory\n")
        self.reject(source.replace("heap(48)","heap(48, static)"),"exceeds heap")
        self.output(source.replace("heap(48)","heap(256, static)"),"10\n")

    def test_read_only_row_print_loans_end_before_mutation(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(f"""
struct Row {{ int x; double y }}
{layout} xs=[Row(1,2.5),Row(3,4.5)]
print(xs)
xs[0].x=9
print(xs,xs[0])
""")
                self.assertEqual(self.command("run").stdout,
                    b"[Row(x=1, y=2.5), Row(x=3, y=4.5)]\n[Row(x=9, y=2.5), Row(x=3, y=4.5)] Row(x=9, y=2.5)\n")
                asm=self.command("build", "--asm", "--no-cache").stdout
                self.assertIn(b"<rt_new_unique_rows>", asm)
                self.assertNotIn(b"<rt_rows_", asm)
                self.assertNotIn(b"<rt_copy_packed>", asm)
                report=self.command("lower").stdout
                self.assertIn(b"16-byte compile-time read-only row loan", report)

    def test_native_soa_growth_preserves_overlapping_columns_in_emitted_binary(self):
        self.source("""
struct Row { uint8 id; double v; int x }
n=read_int(stdin)
soa xs=[Row(0,0.25,0)]
for i in 1..n { xs.append(Row((uint8)(i&255),(double)i+0.25,i)) }
int64 ids=0
int64 values=0
int64 xsums=0
for i in 0..n {
    ids+=(int64)xs[i].id
    values+=(int64)(xs[i].v*4.0)
    xsums+=(int64)xs[i].x
}
print(ids,values,xsums,xs.len())
""")
        for target in ("v1", "v3"):
            self.assertEqual(self.command("run", "--target="+target, stdin=b"25000\n").stdout,
                             b"3180276 1250075001 312512500 25001\n")
            self.assertIn(b"<rt_new_unique_rows>", self.command("build", "--asm", "--no-cache", "--target="+target).stdout)

    def test_native_plain_aggregate_row_get_set_and_nested_columns(self):
        source = """
struct Pair { int x; double y }
struct Outer { int8 id; Pair pos; uint16 check }
n=read_int(stdin)
LAYOUT xs=[Outer(1,Pair(2,3.5),6),Outer(7,Pair(8,9.5),11)]
r=xs[n]
xs[n]=Outer(5,Pair(17,-4.25),9)
xs[0].pos=Pair(19,81.75)
print(r,xs[n],xs[0],xs[1])
"""
        expected = (b"Outer(id=7, pos=Pair(x=8, y=9.5), check=11) "
                    b"Outer(id=5, pos=Pair(x=17, y=-4.25), check=9) "
                    b"Outer(id=1, pos=Pair(x=19, y=81.75), check=6) "
                    b"Outer(id=5, pos=Pair(x=17, y=-4.25), check=9)\n")
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(source.replace("LAYOUT", layout))
                self.assertEqual(self.command("run", stdin=b"1\n").stdout, expected)
                for bad in (b"-1\n", b"2\n"):
                    self.assertIn(b"OutOfBounds", self.command("run", stdin=bad, status=1).stderr)
                listing = self.command("build", "--asm", "--no-cache").stdout
                self.assertIn(b"<rt_read_unique_row>", listing)
                self.assertIn(b"<rt_write_unique_row>", listing)
                self.assertNotIn(b"<rt_rows_", listing)

    def test_native_plain_row_insert_remove_clone_and_extension(self):
        source = """
struct Pair { int x; double y }
n=read_int(stdin)
LAYOUT xs=[Pair(1,2.5),Pair(3,4.5)]
xs.insert(n,Pair(7,8.25))
r=xs.remove(-1)
q=xs.pop()
ys=copy(xs)
ys.append(Pair(11,12.25))
xs.extend(ys)
xs.extend(xs)
print(r,q,xs[0],xs[-1],xs.len(),ys.len())
"""
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(source.replace("LAYOUT", layout))
                self.assertEqual(self.command("run", stdin=b"1\n").stdout,
                                 b"Pair(x=3, y=4.5) Pair(x=7, y=8.25) Pair(x=1, y=2.5) Pair(x=11, y=12.25) 6 2\n")
                self.assertIn(b"OutOfBounds", self.command("run", stdin=b"3\n", status=1).stderr)
                listing=self.command("build", "--asm", "--no-cache").stdout
                for helper in (b"<rt_insert_unique_row>", b"<rt_remove_unique_row>", b"<rt_clone_unique_rows>", b"<rt_extend_unique_rows>"):
                    self.assertIn(helper, listing)
                self.assertNotIn(b"<rt_rows_", listing)
        self.source("""
struct Row { int x; double y; uint16 z }
aos xs=[Row(1,2.5,3)]
soa ys=[Row(4,5.5,6),Row(7,8.5,9)]
xs.extend(ys)
ys.extend(xs)
print(xs[0],xs[1],xs[2],ys[-1],xs.len(),ys.len())
""")
        self.assertEqual(self.command("run").stdout,
                         b"Row(x=1, y=2.5, z=3) Row(x=4, y=5.5, z=6) Row(x=7, y=8.5, z=9) Row(x=7, y=8.5, z=9) 3 5\n")
        self.assertIn(b"<rt_extend_unique_rows>", self.command("build", "--asm", "--no-cache").stdout)

    def test_tuple_updates_nested_row_constraints_once(self):
        prefix = """
struct Span { int start; int end; invariant start < end }
dataclass Cell { Span span; int id; str name }
soa rows = [Cell(Span(1,2), 7, "abc")]
"""
        self.output(prefix + """
rows[0].span.start, rows[0].span.end, rows[0].name = 5, 6, "def"
for p in rows { p.span.start, p.span.end = 10, 12 }
print(rows)
""", "[Cell(span=Span(start=10, end=12), id=7, name=def)]\n")
        self.fails(prefix + "rows[0].span.start, rows[0].span.end = 6, 5", "InvariantFailed")

    def test_tuple_updates_containing_object_at_single_boundary(self):
        prefix = """
struct Span { int a; int b; invariant a < b }
dataclass Box { list(Span) rows; int limit; invariant rows[0].b <= limit }
box = Box([Span(1,2)], 4)
box.rows[0].a, box.rows[0].b, box.limit = 5, 6, """
        self.output(prefix + "8\nprint(box)", "Box(rows=[Span(a=5, b=6)], limit=8)\n")
        self.fails(prefix + "5", "InvariantFailed")

    def test_tuple_writes_snapshot_managed_cells(self):
        self.output("""
struct P { str label; list(int) values; int id }
aosoa(4) ps = [P("x",[1,2],1), P("y",[3,4],2)]
ps[1].label, ps[1].values, ps[0].label, ps[0].values = ps[0].label, ps[0].values, ps[1].label, ps[1].values
ps[0].values.append(5)
print(ps)
""", "[P(label=y, values=[3, 4, 5], id=1), P(label=x, values=[1, 2], id=2)]\n")

    def test_tuple_writes_on_distinct_record_columns(self):
        self.output(POINT + """
soa pairs = [(Point(2,4), Point(1,8))]
for p, q in pairs { p.x, q.y = q.y, p.x }
print(pairs)
""", "[(Point(x=8, y=4), Point(x=1, y=2))]\n")

    def test_overlapping_tuple_row_writes_are_rejected(self):
        prefix = POINT + "soa ps = [Point(1, 2), Point(3, 4)]\n"
        for statement in [
            "ps[0].x, ps[0].x = 5, 7",
            "ps[0].x, ps = 5, [Point(1,2)]",
            "for p in ps { p.x, p = 4, Point(5,6) }",
            "i = 0\nps[i].x, ps[1].x = 4, 7",
            "i = 1\nps[i].x, i = 7, 0",
            "ps[0].x, ps[-1].x = 4, 7",
        ]:
            with self.subTest(statement=statement):
                self.reject(prefix + statement, "overlapping tuple assignment")

    def test_tuple_row_indices_follow_rhs_once(self):
        self.output(POINT + """
coordinate() { print("value"); return 42 }
offset() { print("index"); return 0 }
soa ps = [Point(1,2)]
ps[offset()].x, value = coordinate(), 7
print(ps, value)
""", "value\nindex\n[Point(x=42, y=2)] 7\n")

    def test_destructure_into_complete_rows(self):
        prefix = POINT + "soa ps = [Point(1,2), Point(3,4)]\n"
        self.output(prefix + "ps[0], ps[1] = ps[1], ps[0]\nprint(ps)",
                    "[Point(x=3, y=4), Point(x=1, y=2)]\n")
        for body in ["ps[0], ps[0].x = ps[1], 1", "ps[0].x, ps[0] = 1, ps[1]"]:
            with self.subTest(body=body):
                self.reject(prefix + body, "overlapping tuple assignment")

    def test_sliced_and_filtered_results_outlive_source(self):
        self.output(POINT + """
build(int n) {
    aosoa(8) xs = [Point(i, i*i) for i in 1..n]
    return xs[:]
}
xs = build(9)
soa ys = [p for p in xs if p.x > 3]
xs[0].y = 0
print(xs.len(), ys, xs[1].y)
""", '9 [Point(x=4, y=16), Point(x=5, y=25), Point(x=6, y=36), Point(x=7, y=49), Point(x=8, y=64), Point(x=9, y=81)] 4\n')

    def test_functions_read_different_layouts_and_steps(self):
        self.output(POINT + """
sum_x(list(Point) items) {
    result = 0
    for p in items { result += p.x }
    return result
}
aos xs = [Point(i, -i) for i in 0..9]
soa ys = xs
aosoa(4) zs = ys
print(sum_x(xs), sum_x(ys[:]), sum_x(zs[:]))
""", '45 45 45\n')

    def test_property_setter_and_nested_record(self):
        self.output("""
dataclass Child {
    int x
    get a() { return x }
    set a(int n) { x = n }
}
dataclass Parent { Child child; int y }
soa xs = [Parent(Child(1), 5)]
xs[0].child.a++
for p in xs { p.child.a += p.y }
print(xs[0].child.x)
""", "7\n")

    def test_nested_list_methods_indexing_and_iteration(self):
        self.output("""
dataclass R { list(list(int)) grid }
soa ps = [R([[1,2],[3,4]])]
for p in ps { p.grid[0][1]++; p.grid[1].append(9) }
for line in ps[0].grid { line.append(77) }
print(ps)
""", "[R(grid=[[1, 3, 77], [3, 4, 9, 77]])]\n")

    def test_destructured_list_fields_are_mutable_borrows(self):
        self.output("""
xs = [(1, [2, 3]), (4, [5, 6])]
for value, cells in xs {
    for c in cells { c += value }
    cells.append(value)
}
print(xs)
""", "[(1, [3, 4, 1]), (4, [9, 10, 4])]\n")

    def test_nested_and_container_invariants(self):
        for source in [
            "dataclass R { int x; invariant x < 5 }\nsoa xs=[R(4)]\nxs[0].x++",
            "dataclass R { int x; invariant x < 5 }\naosoa(8) xs=[R(4)]\nfor r in xs { r.x++ }",
            "dataclass R { list(int) a; invariant a.len()<3 }\nsoa xs=[R([1,2])]\nxs[0].a.append(3)",
            POINT + "dataclass Box { list(Point) items; invariant items.len()<2 }\n"
            "box=Box([Point(1,2)])\nbox.items.append(Point(3,4))",
            "dataclass C { int x; invariant x > 0 }\ndataclass R { C c }\n"
            "soa xs=[R(C(1))]\nxs[0].c.x--",
        ]:
            with self.subTest(source=source):
                self.fails(source, "InvariantFailed")

    def test_clear_and_remove_invalidate_index_proofs(self):
        for change in ["xs.clear()", "_=xs.pop()", "_=xs.remove(0)"]:
            with self.subTest(change=change):
                self.fails(POINT + "soa xs=[Point(1,2)]\n" + change + "\nprint(xs[0].x)", "OutOfBounds")

    def test_bad_index_diagnostics_and_recovery(self):
        self.output(POINT + """
aosoa(4) xs = [Point(1, 2)]
idx = -1
match xs[idx].x { ok(v) => print(v) panic(e) => print(e) }
match xs[-2] { ok(v) => print(v) panic(e) => print(e) }
print(xs[-1])
""", "OutOfBounds\nOutOfBounds\nPoint(x=1, y=2)\n")

    def test_cross_layout_equality_membership_and_search(self):
        self.output("""
dataclass P { int x; int y; operator ==(P r) { return x == r.x } }
aosoa(line) xs = [P(1, 2), P(2, 3), P(1, 9)]
soa ys = [P(1, 0), P(2, 0), P(1, 0)]
print(P(1, 999) in xs, P(8, 3) not in xs, xs.count(P(1, 0)), xs.index(P(1, 0)))
print(xs == ys, xs != ys, xs.index(P(9, 0)) ?? 42)
""", "true true 2 0\ntrue false 42\n")

    def test_growth_with_mixed_numeric_and_managed_fields(self):
        source = """
dataclass R { int8 x; float y; str s }
LAYOUT list(R) xs = []
for i in 0..4000 { xs.append(R((int8)(i%100), (float)i, "v"+str(i))) }
ys = xs[1:]
ys.reverse()
ys.insert(0, R(7, 1.0, "first"))
print(ys[0], ys[1], ys[-1])
ys.clear()
print(xs[-1])
"""
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout),
                            'R(x=7, y=1.0, s=first) R(x=0, y=4000.0, s=v4000) R(x=1, y=1.0, s=v1)\nR(x=0, y=4000.0, s=v4000)\n')

    def test_stable_permutation_preserves_columns(self):
        source = """
dataclass Pair {
    int key
    str label
    operator <(Pair next) { return key < next.key }
}
LAYOUT ps = [Pair(5, "a"), Pair(1, "b"), Pair(9, "c"), Pair(1, "d"), Pair(2, "e")]
other = ps.sorted()
print([p.label for p in other], [p.label for p in ps])
ps.sort()
print(ps == other)
"""
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), "[b, d, e, a, c] [a, b, c, d, e]\ntrue\n")

    def test_native_plain_row_stable_sort_uses_private_index_owners(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.source(f"""
struct Row {{ int x; int id }}
n=read_int(stdin)
{layout} xs=[Row(3,0),Row(1,1),Row(3,2),Row(2,3),Row(1,4)]
for i in 1..n {{ xs.append(Row(i%3,i+5)) }}
xs.sort(key = (p) {{ return p.x }})
print(xs)
""")
                expected=(b"[Row(x=0, id=8), Row(x=1, id=1), Row(x=1, id=4), Row(x=1, id=6), "
                          b"Row(x=1, id=9), Row(x=2, id=3), Row(x=2, id=7), Row(x=3, id=0), Row(x=3, id=2)]\n")
                for target in ("v1", "v3"):
                    self.assertEqual(self.command("run", "--target="+target, stdin=b"4\n").stdout, expected)
                    listing=self.command("build", "--asm", "--no-cache", "--target="+target).stdout
                    for helper in (b"<rt_new_unique_rows>", b"<rt_new_unique_order>", b"<rt_sort_unique_rows>"):
                        self.assertIn(helper, listing)
                    for helper in (b"<rt_rows_", b"<rt_copy_packed>", b"<rt_set_packed>"):
                        self.assertNotIn(helper, listing)
                    report=self.command("lower", "--target="+target).stdout
                    self.assertEqual(report.count(b"move private row sort buffer without retain"),3)

    def test_order_failure_keeps_original(self):
        self.output("""
dataclass N {
    int x
    operator <(N n) { if x == 9 { err("stop") }; return x < n.x }
}
soa ps = [N(6), N(4), N(3), N(9), N(2)]
match ps.sort() { err(e) => print(e) }
print([p.x for p in ps])
""", "stop\n[6, 4, 3, 9, 2]\n")

    def test_inconsistent_comparator_permutation(self):
        self.source("""
dataclass N { int x; operator <(N n) { return true } }
soa ps = [N(i) for i in 1..211]
ps.sort()
for p in ps { print(p.x) }
""")
        result = self.command("run")
        self.assertEqual(sorted(map(int, result.stdout.split())), list(range(1, 212)))

    def test_lexicographic_tuple_sort_against_python(self):
        rng = random.Random(17403)
        for n in (0, 1, 2, 3, 7, 8, 15, 19, 31, 32, 33, 63):
            with self.subTest(n=n):
                pairs = [(rng.randrange(5), rng.randrange(-50, 51)) for _ in range(n)]
                self.output(f"aosoa(8) list((int, int)) ps = {pairs}\nps.sort()\nprint(ps)",
                            f"{sorted(pairs)}\n")

    def test_memory_bound_includes_shape_and_block_padding(self):
        for layout, size in [("aos", 48), ("soa", 48), ("aosoa(8)", 80), ("aosoa(line)", 128)]:
            source = f"""
dataclass Entry {{ int8 x; int y; int8 z }}
sample() heap({size}, static) {{
    {layout} xs = [Entry(1, 2, 3), Entry(4, 5, 6)]
    return xs
}}
print(sample()[1].z)
"""
            with self.subTest(layout=layout):
                self.output(source, "6\n")
                self.assertIn(f"heap: at most {size} bytes".encode(), self.command("bounds").stdout)
                self.reject(source.replace(f"heap({size},", f"heap({size-1},"), "exceeds heap")

    def test_allocation_failure_before_use(self):
        self.output(POINT + """
denied() heap(0) {
    soa list(Point) xs = []
    xs.append(Point(1, 2))
    print("late")
}
match denied() { err(OutOfMemory e) => print(e) }
""", "OutOfMemory\n")

    def test_incremental_layout_change_and_regeneration(self):
        for layout in ["aos", "soa", "aosoa(8)", "soa", "aosoa(line)", "aos"]:
            self.source(POINT + layout + """ xs=[Point(i, 2*i) for i in 1..200]
for p in xs { p.y += p.x }
print(xs[-1].y)
""")
            self.assertEqual(self.command("run").stdout, b"600\n")
            self.assertEqual(self.command("run", "--no-cache").stdout, b"600\n")

    def test_unsupported_annotations_and_ambiguous_bindings(self):
        for source, message in [
            ("soa xs=[1,2]", "requires a list of records"),
            ('aos xs="x"', "requires a list of records"),
            ("aosoa(3) xs=[Point(1,2)]", "power of two"),
            ("aosoa(0) xs=[Point(1,2)]", "power of two"),
            ("soa xs=[Point(1,2)]\naos xs=[Point(3,4)]", "requires a new binding"),
            ("soa _=[Point(1,2)]", "requires one named"),
            ("xs=[(1,2)]\nfor a,b,c in xs { print(a) }", "expected 2 loop variables"),
            ("xs=[Point(1,2)]\nxs.sort()", "requires a total order"),
        ]:
            with self.subTest(source=source):
                self.reject(POINT + source, message)

    def test_no_subclass_truncation(self):
        prefix = "dataclass A { int x }\ndataclass B extends A { int y }\n"
        for body in [
            "list(A) xs=[B(1,2)]",
            "xs=[A(1), B(1,2)]",
            "xs=[B(1,2), A(1)]",
            "xs=[A(1)]\nxs.append(B(2,3))",
            "xs=[A(1)]\nxs[0]=B(1,2)",
            "xs=[A(1)]\nxs[0], _ = B(1,2), 3",
            "xs=[A(1)]\nfor a in xs { a, _ = B(1,2), 3 }",
            "xs=[A(1)]\nfor a in xs { a=B(1,2) }",
        ]:
            with self.subTest(body=body):
                self.reject(prefix + body, "dynamic view")

    def test_immutable_and_borrowed_targets(self):
        for source, message in [
            ("let xs=[Point(1,2)]\nfor p in xs {p.x++}", "immutable"),
            ("xs=[Point(1,2)]\nfor p in xs {xs.append(p)}", "borrowed"),
            ("xs=[Point(1,2)]\nys=xs\nys[0].x++\nprint(xs)", "moved"),
            ("xs=[Point(1,2)]\nfor p in xs {xs.clear()}", "borrowed"),
            ("dataclass R { list(int) a }\nxs=[R([3,4])]\nfor x in xs[0].a {xs[0]=R([8])}", "borrowed"),
        ]:
            with self.subTest(source=source):
                self.reject(POINT + source, message)


OPS = "union Op { Push(int v); Add(); Mul(); Jump(int to, bool cond); Half(double f) }\n"


class UnionLists(CompilerCase):
    def test_methods_indexing_matching_and_layouts(self):
        source = OPS + """mut LAYOUT prog = [Push(2), Push(3), Add(), Push(4), Mul()]
prog.append(Half(0.5))
prog[0] = Push(5)
print(prog.len(), prog[0], prog[5])
mut stack = [0]
for op in prog {
    match op {
        Push(v) => stack.append(v)
        Add() => stack.append(stack.pop() + stack.pop())
        Mul() => stack.append(stack.pop() * stack.pop())
        Jump(to, cond) => print(to, cond)
        Half(f) => print(f)
    }
}
print(stack)
let last = prog.pop()
prog.insert(0, Jump(3, true))
print(last, prog[0] == Jump(3, true), prog[1] == Add(), Mul() in prog)
let saved = copy(prog)
prog[1] = Add()
prog.reverse()
let rest = [op for op in prog if op != Add()]
print(saved[1], prog, rest.len(), str(prog[0]), f"{prog[-1]}")
"""
        expected = ("6 Push(v=5) Half(f=0.5)\n0.5\n[0, 32]\n"
                    "Half(f=0.5) true false true\n"
                    "Push(v=5) [Mul(), Push(v=4), Add(), Push(v=3), Add(), Jump(to=3, cond=true)] "
                    "4 Mul() Jump(to=3, cond=true)\n")
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)

    def test_functions_fields_and_growth(self):
        self.output("""
union Light { Red(); Amber(); Green() }
union Shape { Circle(int r); Rect(int w, int h) }
dataclass Scene { str name; list(Shape) shapes }
Light next(Light l) {
    match l {
        Red() => return Green()
        Green() => return Amber()
        Amber() => return Red()
    }
}
cycle(list(Light) xs) {
    mut list(Light) out = []
    for l in xs { out.append(next(l)) }
    return out
}
int panic area(Shape s) {
    match s {
        Circle(r) => return 3 * r * r
        Rect(w, h) => return w * h
    }
}
total(list(Shape) xs) {
    mut t = 0
    for s in xs { t += area(s) }
    return t
}
generic T
count(list(T) xs, T x) {
    mut n = 0
    for y in xs { if y == x { n += 1 } }
    return n
}
let lights = cycle([Red(), Green(), Amber(), Red()])
print(lights, count(lights, Green()))
let scene = Scene("s", [Circle(1), Rect(2, 3)])
print(total(scene.shapes), scene)
mut list(Shape) many = []
for i in 0..1000 { many.append(Rect(i, 2) if i % 2 == 0 else Circle(i)) }
print(many.len(), total(many), many[999])
many.remove(1)
print(many.len(), many[0], many[1])
""", "[Green(), Amber(), Red(), Green()] 2\n"
             "9 Scene(name=s, shapes=[Circle(r=1), Rect(w=2, h=3)])\n"
             "1001 500500500 Circle(r=999)\n"
             "1000 Rect(w=0, h=2) Rect(w=2, h=2)\n")

    def test_union_fields_in_record_and_tuple_rows(self):
        source = """
union Op { Push(int v); Jump(int to, bool c); Half(double f); Nop() }
dataclass Ins { int line; Op op; bool hot }
mut LAYOUT xs = [Ins(1, Push(5), true), Ins(2, Jump(7, false), false)]
xs.append(Ins(3, Half(0.25), true))
xs.insert(0, Ins(0, Nop(), false))
xs[1].op = Jump(9, true)
xs[2].line += 10
print(xs[1].op, xs[2], xs.len())
mut total = 0
for i in xs {
    match i.op {
        Push(v) => total += v
        Jump(to, c) => total += to if c else 0
        Half(_) => total += 1
        Nop() => total += 100
    }
    i.hot = !i.hot
}
print(total, xs)
let o = xs[3].op
xs.reverse()
print(o, xs[0].op == Half(0.25), xs.pop(), xs.len())
let pairs = [(n, Push(n)) for n in 0..3]
let (k, op) = pairs[2]
print(pairs, k, op)
"""
        expected = ("Jump(to=9, c=true) Ins(line=12, op=Jump(to=7, c=false), hot=false) 4\n"
                    "110 [Ins(line=0, op=Nop(), hot=true), Ins(line=1, op=Jump(to=9, c=true), hot=false), "
                    "Ins(line=12, op=Jump(to=7, c=false), hot=true), Ins(line=3, op=Half(f=0.25), hot=false)]\n"
                    "Half(f=0.25) true Ins(line=0, op=Nop(), hot=true) 3\n"
                    "[(0, Push(v=0)), (1, Push(v=1)), (2, Push(v=2)), (3, Push(v=3))] 2 Push(v=2)\n")
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)

    def test_layout_report_names_tag_and_payload_cells(self):
        self.source(OPS + "prog = [Push(2), Half(0.5)]\nprint(prog)\n")
        report = self.command("layout").stdout.decode()
        self.assertIn("  tag uint8   offset 0   stride 24", report)
        self.assertIn("  payload 2 uint64   offset 16   stride 24", report)

    def test_rejections(self):
        for source, message in [
            ("union S { A(int x); B(str s) }\nxs = [A(1), B(\"q\")]\nprint(xs)",
             "lists of unions whose variants hold strings, lists or records"),
            (OPS + "mut xs = [Push(1), Add()]\nxs.sort()\nprint(xs)", "sorting Op requires a total order with operator <"),
            (OPS + "dataclass W { Op op }\ndataclass P { W w }\nxs = [P(W(Add()))]\nprint(xs)", "inside collection rows"),
            ("union S { A(str s) }\ndataclass P { S s }\nxs = [P(A(\"x\"))]\nprint(xs)", "inside collection rows"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class NestedRecordLists(CompilerCase):
    def test_boards_build_read_and_change_in_place(self):
        self.output("""
dataclass Cell { int x; int y; bool alive; str tag }
make_board(int n) {
    mut list(list(Cell)) board = []
    for y in 0..n - 1 {
        mut list(Cell) row = []
        for x in 0..n - 1 { row.append(Cell(x, y, (x + y) % 2 == 0, "c")) }
        board.append(row)
    }
    return board
}
count_alive(list(list(Cell)) board) {
    mut n = 0
    for row in board {
        for c in row { if c.alive { n += 1 } }
    }
    return n
}
mut board = make_board(3)
print(count_alive(board), board.len(), board[2].len(), board[1][2])
for i in 0..2 { board[i][i].alive = false }
board[0][1].tag = "edge"
print(count_alive(board), board[0][1].tag, board[2][2].alive)
let last = board.pop()
board.insert(0, last)
board.reverse()
board.extend([[Cell(9, 9, true, "x")]])
print(board.len(), board[0][0].y, board[3][0].x, last.len())
mut cube = [[[Cell(1, 1, true, "a")], [Cell(2, 2, false, "b")]]]
cube[0][1].append(Cell(3, 3, true, "c"))
cube[0][0][0].x = 100
print(cube, cube[0][1].len())
board.clear()
print(board)
""", "5 3 3 Cell(x=2, y=1, alive=false, tag=c)\n2 edge false\n4 1 9 3\n"
             "[[[Cell(x=100, y=1, alive=true, tag=a)], [Cell(x=2, y=2, alive=false, tag=b), "
             "Cell(x=3, y=3, alive=true, tag=c)]]] 2\n[]\n")

    def test_inner_list_methods_slices_equality_and_comprehensions(self):
        self.output("""
dataclass P { int x; str n }
mut grid = [[P(1, "a"), P(2, "b")], [P(3, "c")]]
grid[0][1] = P(20, "B")
grid[1].insert(0, P(0, "z"))
let popped = grid[0].pop()
grid[1].remove(1)
grid[0] = [P(7, "q"), P(8, "r")]
for row in grid { row.append(P(9, "n")) }
for row in grid {
    for p in row { p.x += 1 }
}
print(grid, popped)
let made = [[P(i * 10 + j, "m") for j in 0..i] for i in 0..2]
print(made[1:], made[:1], made[:][0].len())
let same = [[P(8, "q")]]
print(same == [[P(8, "q")]], same == [[P(8, "r")]], [P(1, "a")] in grid, [P(8, "q"), P(9, "r"), P(10, "n")] in grid)
print(grid != [[P(1, "z")]], made.count([P(0, "m")]), made.index([P(10, "m"), P(11, "m")]))
""", '[[P(x=8, n=q), P(x=9, n=r), P(x=10, n=n)], [P(x=1, n=z), P(x=10, n=n)]] P(x=20, n=B)\n[[P(x=10, n=m), P(x=11, n=m)], [P(x=20, n=m), P(x=21, n=m), P(x=22, n=m)]] [[P(x=0, n=m)]] 1\ntrue false false true\ntrue 1 1\n')

    def test_rejections(self):
        for source, message in [
            ("dataclass P { int x }\nlet grid = [[P(1)]]\ngrid[0][0].x = 2", "cannot change immutable binding 'grid'"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class RecordListsInRows(CompilerCase):
    def test_record_list_fields_change_through_the_row(self):
        source = """
dataclass Player { str name; int score }
dataclass Team { str name; list(Player) players; list(list(Player)) squads }
mut LAYOUT teams = [Team("a", [Player("x", 1), Player("y", 2)], [[Player("s", 3)]]), Team("b", [], [])]
let gone = teams[0].players.pop()
teams[0].players.insert(0, Player("q", 9))
teams[0].squads[0].append(Player("t", 4))
teams[0].squads[0][1].score = 40
teams[1].squads.append([Player("u", 6)])
teams[1].players = [Player("v", 8)]
print(gone, teams)
let copied = copy(teams)
teams[0].players[0].score = 0
print(copied[0].players[0].score, teams[0].players[0].score)
for t in teams { t.players.append(Player("new", 0)) }
for t in teams {
    mut total = 0
    for p in t.players { total += p.score }
    print(t.name, total, t.players.len())
}
print(Team("b", [Player("v", 8), Player("new", 0)], [[Player("u", 6)]]) in teams)
teams.remove(0)
print(teams.len(), teams[0].squads)
"""
        expected = ("Player(name=y, score=2) [Team(name=a, players=[Player(name=q, score=9), Player(name=x, score=1)], "
                    "squads=[[Player(name=s, score=3), Player(name=t, score=40)]]), Team(name=b, "
                    "players=[Player(name=v, score=8)], squads=[[Player(name=u, score=6)]])]\n"
                    "9 0\na 1 3\nb 8 2\ntrue\n1 [[Player(name=u, score=6)]]\n")
        for layout in ("aos", "soa", "aosoa(8)"):
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)


class VectorRows(CompilerCase):
    def test_vector_fields_and_lists_of_vectors(self):
        source = """
dataclass Particle { float4 pos; float4 vel; double mass }
mut LAYOUT ps = [Particle(float4(0.0, 0.0, 0.0, 1.0), float4(1.0, 2.0, 3.0, 0.0), 2.0) for i in 0..3]
for step in 0..1 {
    for p in ps { p.pos = p.pos + p.vel * 0.5 }
}
ps[1].vel.x = -1.0
ps.insert(0, ps[1])
print(ps[0], ps[4].pos, ps.len())
mut xs = [float3(1.0, 2.0, 3.0), float3(0.5, 0.5, 0.5)]
xs.append(float3(7.0, 8.0, 9.0))
xs[1].x = 4.0
mut total = float3(0.0, 0.0, 0.0)
for v in xs { total = total + v }
let ys = [v * 2.0 for v in xs]
mut ids = [int4(1, 2, 3, 4)]
ids[0].w += 10
let wide = [float8(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0)]
print(xs, total.sum(), ys[2], ids, wide[0].sum())
"""
        expected = ("Particle(pos=float4(1.0, 2.0, 3.0, 1.0), vel=float4(-1.0, 2.0, 3.0, 0.0), mass=2.0) "
                    "float4(1.0, 2.0, 3.0, 1.0) 5\n"
                    "[float3(1.0, 2.0, 3.0), float3(4.0, 0.5, 0.5), float3(7.0, 8.0, 9.0)] 35.0 "
                    "float3(14.0, 16.0, 18.0) [int4(1, 2, 3, 14)] 36.0\n")
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)

    def test_vectors_still_have_no_list_equality(self):
        self.reject("xs = [float3(1.0, 2.0, 3.0)]\nprint(float3(1.0, 2.0, 3.0) in xs)", "operator 'in' is not defined for float3")


class SortKeys(CompilerCase):
    def test_key_and_reverse_sort_stably(self):
        source = """
dataclass P { str name; int age }
dataclass Team { str name; list(P) players }
age_of(P p) { return p.age }
mut LAYOUT ps = [P("a", 3), P("b", 1), P("c", 2), P("d", 1)]
print(ps.sorted(key = (p) { return p.age }))
print(ps.sorted(key = age_of, reverse = true))
print(ps.sorted(key = (p) { return p.name }, reverse = true))
ps.sort(key = (p) { return (p.age, p.name) })
print(ps)
let base = 10
mut teams = [Team("t", [P("x", 2), P("y", 9), P("z", 1)])]
teams[0].players.sort(key = (p) { return base - p.age })
mut xs = [3, 1, 2, 1]
xs.sort(reverse = true)
let pairs = [(2, "x"), (1, "y")]
print(teams[0].players, xs, [5, 7, 6].sorted(reverse = true), pairs.sorted(reverse = true))
"""
        expected = ("[P(name=b, age=1), P(name=d, age=1), P(name=c, age=2), P(name=a, age=3)]\n"
                    "[P(name=a, age=3), P(name=c, age=2), P(name=b, age=1), P(name=d, age=1)]\n"
                    "[P(name=d, age=1), P(name=c, age=2), P(name=b, age=1), P(name=a, age=3)]\n"
                    "[P(name=b, age=1), P(name=d, age=1), P(name=c, age=2), P(name=a, age=3)]\n"
                    "[P(name=y, age=9), P(name=x, age=2), P(name=z, age=1)] [3, 2, 1, 1] [7, 6, 5] [(2, x), (1, y)]\n")
        for layout in ("aos", "soa", "aosoa(8)"):
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), expected)

    def test_keys_on_lists_of_numbers_and_strings(self):
        self.output("""
dataclass Bag { str name; list(int) items }
mut xs = [3, -5, 1, -2, 4]
print(xs.sorted(key = (x) { return abs(x) }), xs.sorted(key = (x) { return x * x }, reverse = true))
xs.sort(key = (x) { return -x })
mut words = ["pear", "fig", "banana", "kiwi"]
words.sort(key = (w) { return w.len() })
print(xs, words, ["bb", "a", "ccc"].sorted(key = (w) { return (w.len(), w) }, reverse = true))
mut bags = [Bag("y", [3, 1, 2])]
bags[0].items.sort(key = (v) { return -v })
mut grid = [[3, 1], [2]]
grid[0].sort(key = (v) { return v })
print(bags, grid, [[1, 2], [3], []].sorted(key = (r) { return r.len() }))
""", "[1, -2, 3, 4, -5] [-5, 4, 3, -2, 1]\n[4, 3, 1, -2, -5] [fig, pear, kiwi, banana] [ccc, bb, a]\n"
             "[Bag(name=y, items=[3, 2, 1])] [[1, 3], [2]] [[], [3], [1, 2]]\n")

    def test_rejections(self):
        for source, message in [
            ("xs = [[3], [1]]\nprint(xs.sorted())", "ordering is not defined for list(int), sort it with a key"),
            ("xs = [3, 1]\nprint(xs.sorted(3))", "sorted takes only key and reverse"),
            ("let xs = [3, 1]\nlet r = xs[0] > 1\nprint(xs.sorted(reverse = r))", "reverse must be true or false at compile time"),
            ("dataclass P { int x }\nps = [P(1)]\nprint(ps.sorted(reverse = true))", "sorting P requires a total order"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class ExtremeKeys(CompilerCase):
    def test_min_and_max_with_keys_and_tuples(self):
        self.output("""
dataclass P { str name; int age }
let ps = [P("a", 3), P("b", 1), P("c", 3), P("d", 1)]
print(ps.min(key = (p) { return p.age }), ps.max(key = (p) { return p.age }))
let xs = [3, -7, 5]
print(xs.min(key = (x) { return abs(x) }), xs.max(key = (x) { return abs(x) }), xs.min(), xs.max())
let pairs = [(2, "b"), (1, "z"), (2, "a")]
print(pairs.min(), pairs.max(), ["pear", "fig"].max(key = (w) { return w.len() }))
let grid = [[1, 2], [3], [4, 5, 6]]
print(grid.max(key = (r) { return r.len() }), ps[1:1].min(key = (p) { return p.age }) ?? P("none", 0))
""", "P(name=b, age=1) P(name=a, age=3)\n3 -7 -7 5\n(1, z) (2, b) pear\n[4, 5, 6] P(name=none, age=0)\n")

    def test_rejections(self):
        for source, message in [
            ("let xs = [3, 1]\nprint(xs.min(3))", "min takes only key"),
            ("dataclass P { int x }\nlet ps = [P(1)]\nprint(ps.max())", "operator 'max' is not defined for P and P"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
