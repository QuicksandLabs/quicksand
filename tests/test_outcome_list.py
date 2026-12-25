from test_outcome_text import OutcomeCase


class OutcomeList(OutcomeCase):
    def test_escaping_scalar_ranges_and_fixed_arrays_use_native_owners(self):
        source = """struct Bad { list(int) a; list(int) b }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, int n) heap(4096) {
    int four[4] = [n, 20, 30, 40]
    if n > 3 { err(Bad(xs[1:], four)) }
    return n
}
n = read_int(stdin)
small = [1, 2, n]
large = [1, 2]
for j in 0..5000 { large.append(j) }
for r in 0..2 {
    match check(small, n) {
        ok(v) => print("ok", v)
        err(Bad b) => { small[1] = 50; print(b.a, b.b) }
        err(e) => print(e)
    }
    match check(large, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.a.len())
        err(e) => print(e)
    }
}
"""
        self.source(source)
        self.outputs({1: "ok 1\nok 1\n" * 3,
                      7: "[2, 7] [7, 20, 30, 40]\nOutOfMemory\n" +
                         "[50, 7] [7, 20, 30, 40]\nOutOfMemory\n" * 2})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_snapshot_unique_span:", listing)
        self.assertIn(b"\nrt_array_unique_packed:", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()
        self.source(source.replace("Bad | OutOfMemory", "Bad"))
        rejected = self.command("check", status=1)
        self.assertIn(b"undeclared error type OutOfMemory", rejected.stderr)

    def test_escaping_native_range_coverage_preserves_nominal_failure(self):
        self.source("""struct Bad { list(int) a; list(int) b }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, int n) {
    int four[4] = [n, 20, 30, 40]
    if n > 3 { err(Bad(xs[1:], four)) }
    return n
}
test "native scalar outcome range" {
    xs = [1,2,7]
    match check(xs,7) {
        ok(_) => assert(false)
        err(Bad b) => { xs[1] = 50; assert(b.a[0] == 2); assert(b.b[0] == 7) }
        _ => assert(false)
    }
}
""")
        self.assertIn(b"PASS native scalar outcome range", self.command("test").stdout)
        self.assertIn(b"err.Bad 1 exercised", self.command("cover").stdout)

    def test_native_header_range_preserves_static_positions_and_live_caller(self):
        source = """struct Bad { list(str) items }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(str) ts, int n) {
    if n > 3 { err(Bad(ts[1:])) }
    return n
}
n=read_int(stdin)
ts=["x"+str(n),"literal","y"+str(n)]
match check(ts,n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.items)
    err(e)=>print(e)
}
print(ts)
"""
        variants = (
            (source, "ok 1\n[x1, literal, y1]\n", "[literal, y7]\n[x7, literal, y7]\n", "rt_snapshot_owned_headers"),
            (source.replace("ts[1:]", "ts[:1]"), "ok 1\n[x1, literal, y1]\n", "[x7]\n[x7, literal, y7]\n", "rt_snapshot_owned_headers"),
            (source.replace('["x"+str(n),"literal","y"+str(n)]', '["x","literal","y"]'),
             "ok 1\n[x, literal, y]\n", "[literal, y]\n[x, literal, y]\n", "rt_snapshot_static_headers"),
            (source.replace('["x"+str(n),"literal","y"+str(n)]', '["x"+str(n),"literal"+str(n),"y"+str(n)]')
                   .replace('err(Bad b)=>print(b.items)', 'err(Bad b)=>{ ts[1]="changed"+str(n); print(b.items) }')
                   .replace("ts[1:]", "ts[n%3:]"),
             "ok 1\n[x1, literal1, y1]\n", "[literal7, y7]\n[x7, changed7, y7]\n", "rt_snapshot_owned_headers"),
            (source.replace("list(str)", "list(utf16)")
                   .replace('["x"+str(n),"literal","y"+str(n)]', '[utf16("é"+str(n)),utf16("友"),utf16("𐐨"+str(n))]'),
             "ok 1\n[é1, 友, 𐐨1]\n", "[友, 𐐨7]\n[é7, 友, 𐐨7]\n", "rt_snapshot_owned_headers"),
        )
        for case, ok, err, helper in variants:
            with self.subTest(helper=helper, case=case):
                self.source(case)
                self.outputs({1: ok, 7: err})
                listing=self.command("build", "--asm", "--no-cache").stdout
                self.assertIn(b"\n"+helper.encode()+b":", listing)
                self.assertNotIn(b"\nrt_view_words:", listing)
                self.assertNotIn(b"\nrt_clone:", listing)
                self.assertNotIn(b"\nrt_copy:", listing)
                self.identical_builds()

    def test_scalar_header_range_and_fixed_array_share_native_argument_packet(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(int) a; list(str) b; list(int) d }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(str) ts, int n) {
    int four[4] = [n, 20, 30, 40]
    if n > 3 { err(Bad(xs[1:], ts[:1], four)) }
    return n
}
n = read_int(stdin)
xs = [1, 2, n]
match check(xs, ["x" + str(n), "y"], n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        xs[1] = 50
        print(b.a, b.b, b.d, xs)
    }
    err(e) => print(e)
}
""")
        self.outputs({3: "ok 3\n", 7: "[2, 7] [x7] [7, 20, 30, 40] [1, 50, 7]\n"})
        listing=self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_snapshot_owned_headers", b"rt_snapshot_unique_span", b"rt_array_unique_packed"):
            self.assertIn(b"\n" + helper + b":", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.identical_builds()

    def test_header_range_coverage_keeps_typed_packet_and_live_source(self):
        self.source("""struct Bad { list(str) items }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(str) ts, int n) {
    if n>3 { err(Bad(ts[1:])) }
    return n
}
test "header range snapshot" {
    n=7
    ts=["x"+str(n),"literal","y"+str(n)]
    match check(ts,n) {
        ok(_)=>assert(false)
        err(Bad b)=>{assert(b.items[0]=="literal"); assert(b.items[1]=="y7")}
        err(_)=>assert(false)
        panic(_)=>assert(false)
    }
    assert(ts[0]=="x7")
}
""")
        self.assertIn(b"PASS header range snapshot", self.command("test").stdout)
        self.assertIn(b"err.Bad 1 exercised", self.command("cover").stdout)

    def test_slices_and_arrays_become_independent_lists(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(int) a; list(str) b; list(Part) c; list(int) d }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(str) ts, list(Part) ps, int n) {
    int four[4] = [n, 20, 30, 40]
    if n > 3 { err(Bad(xs[1:], ts[:1], ps[1:], four)) }
    return n
}
n = read_int(stdin)
xs = [1, 2, n]
ps = [Part(1, "p" + str(n)), Part(2, "q"), Part(n, "r" + str(n))]
match check(xs, ["x" + str(n), "y"], ps, n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        xs[1] = 50
        ps[1].name = "changed"
        print(b.a, b.b, b.d, xs)
        for p in b.c { print(p.id, p.name) }
    }
    err(e) => print(e)
}
print(ps[1].name)
""")
        self.outputs({3: "ok 3\nq\n", 7: "[2, 7] [x7] [7, 20, 30, 40] [1, 50, 7]\n2 q\n7 r7\nchanged\n"})

    def test_row_range_native_physical_layout_and_caller_cache(self):
        source = """struct Part { int id; str name }
struct Bad { list(int) a; list(str) b; list(Part) c; list(int) d }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(str) ts, list(Part) ps, int n) {
    int four[4] = [n, 20, 30, 40]
    if n > 3 { err(Bad(xs[1:], ts[:1], ps[1:], four)) }
    return n
}
n = read_int(stdin)
xs = [1, 2, n]
ps = [Part(1, "p" + str(n)), Part(2, "q"), Part(n, "r" + str(n))]
match check(xs, ["x" + str(n), "y"], ps, n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        xs[1] = 50
        ps[1].name = "changed"
        print(b.a, b.b, b.d, xs)
        for p in b.c { print(p.id, p.name) }
    }
    err(e) => print(e)
}
print(ps[1].name)
"""
        for policy in ("aos","soa","aosoa(8)"):
            with self.subTest(policy=policy):
                self.source(source.replace("ps = [", policy+" list(Part) ps = ["))
                self.outputs({7: "[2, 7] [x7] [7, 20, 30, 40] [1, 50, 7]\n2 q\n7 r7\nchanged\n"})
                listing=self.command("build","--asm","--no-cache").stdout
                for helper in (b"rt_snapshot_native_header_rows",b"rt_snapshot_owned_headers",b"rt_snapshot_unique_span"):
                    self.assertIn(b"\n"+helper+b":",listing)
                for helper in (b"rt_copy",b"rt_clone",b"rt_view_words",b"rt_copy_packed",
                               b"rt_drop_packed",b"rt_new_packed",b"rt_push_packed",b"rt_set_packed"):
                    self.assertNotIn(b"\n"+helper+b":",listing)
                self.identical_builds()
        # Only the caller changes. Its fixed literal is now before the
        # escaping range, so both the native source and the nominal
        # result descriptor must be re-proved and cache-invalidated.
        changed=source.replace('Part(1, "p" + str(n)), Part(2, "q")',
                               'Part(1, "q"), Part(2, "p" + str(n))')
        changed=changed.replace('ps[1].name = "changed"', 'ps[0].name = "changed"').replace('print(ps[1].name)','print(ps[0].name)')
        self.source(changed)
        self.outputs({7:"[2, 7] [x7] [7, 20, 30, 40] [1, 50, 7]\n2 p7\n7 r7\nchanged\n"})
        self.identical_builds()

    def test_header_snapshot_static_heap_proof_cannot_ignore_child_allocations(self):
        self.reject("""struct Bad { list(str) items }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(str) ts, int n) heap(0, static) {
    if n > 3 { err(Bad(ts[1:])) }
    return n
}
n=read_int(stdin)
ts=["x"+str(n),"literal","y"+str(n)]
match check(ts,n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.items)
    err(e)=>print(e)
}
print(ts)
""", "cannot prove heap(0, static)")

    def test_nested_wide_and_recursive_elements(self):
        self.source("""struct Tree { int v; list(Tree) kids }
struct Bad { list(list(int)) grid; list(list(str)) words; list(utf16) wide; Tree root; list((int, str)) pairs }
check(int n) {
    list(Tree) leaf = []
    if n > 3 {
        root = Tree(1, [Tree(n, leaf), Tree(3, leaf)])
        err(Bad([[n, 1], [2], []], [["a" + str(n)], ["b", "c"]], [utf16("né" + str(n))], root,
                [(1, "a"), (n, "b" + str(n))]))
    }
    return n
}
n = read_int(stdin)
match check(n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        print(b.grid, b.words, b.wide)
        print(b.root.kids.len(), b.root.kids[0].v, b.root.kids[1].kids.len())
        for id, name in b.pairs { print(id, name) }
    }
    err(e) => print(e)
}
""")
        self.outputs({1: "ok 1\n", 7: "[[7, 1], [2], []] [[a7], [b, c]] [né7]\n2 7 0\n1 a\n7 b7\n"})
        listing=self.command("build","--asm","--no-cache").stdout
        for helper in (b"rt_new_recursive_rows",b"rt_push_recursive_rows",b"rt_read_recursive_row",b"rt_native_outcome_take_recursive_rows"):
            self.assertIn(b"\n"+helper+b":",listing)
        for helper in (b"rt_copy",b"rt_clone",b"rt_copy_packed",b"rt_drop_packed"):
            self.assertNotIn(b"\n"+helper+b":",listing)
        self.identical_builds()

    def test_nested_header_native_child_packets_and_independent_clone(self):
        source = """struct Bad { list(list(str)) words }
check(int n) {
    if n>3 { err(Bad([["a"+str(n)],["b","c"]])) }
    return n
}
n=read_int(stdin)
match check(n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.words)
    err(e)=>print(e)
}
"""
        for case,expected in (
            (source,"[[a7], [b, c]]\n"),
            (source.replace('[["a"+str(n)],["b","c"]]','[["a","x"],["b","c"]]'),"[[a, x], [b, c]]\n"),
            (source.replace("list(list(str))","list(list(utf16))")
                   .replace('[["a"+str(n)],["b","c"]]','[[utf16("é"+str(n))],[utf16("友"),utf16("𐐨")]]'),
             "[[é7], [友, 𐐨]]\n"),
            (source.replace("err(Bad b)=>print(b.words)","err(Bad b)=>{ c=copy(b.words); print(c,b.words) }"),
             "[[a7], [b, c]] [[a7], [b, c]]\n"),
        ):
            with self.subTest(expected=expected):
                self.source(case)
                self.outputs({1:"ok 1\n",7:expected})
                listing=self.command("build","--asm","--no-cache").stdout
                for helper in (b"rt_new_nested_header_rows",b"rt_push_nested_list",b"rt_native_outcome_take_nested_header_rows"):
                    self.assertIn(b"\n"+helper+b":",listing)
                for helper in (b"rt_copy",b"rt_clone",b"rt_copy_packed",b"rt_drop_packed"):
                    self.assertNotIn(b"\n"+helper+b":",listing)
                self.identical_builds()
        self.source(source[:source.index("n=read_int")]+"print(check(read_int(stdin)))\n")
        self.uncaught(7,"err at line 3: Bad {words=[[a7], [b, c]]}\n")

    def test_nested_header_failure_releases_every_completed_child(self):
        self.source("""struct Bad { list(list(str)) words }
int err(Bad | OutOfMemory) check(int n) heap(4096) {
    if n>0 { err(Bad([["a"+str(n)],["b","c"]])) }
    return n
}
int64 panic work(int n) heap(32768) {
    int64 total=0
    for i in 0..n {
        match check(i) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.words.len()
            err(e)=>panic(e)
        }
    }
    return total
}
print(work(read_int(stdin)))
""")
        self.outputs({100001:"200002\n"})
        self.identical_builds()

    def test_empty_lists_stay_usable(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(Part) parts; list(int) xs; list(str) ts; int n }
check(int n) {
    list(Part) parts = []
    list(int) xs = []
    list(str) ts = []
    if n > 3 { err(Bad(parts, xs, ts, n)) }
    return n
}
n = read_int(stdin)
match check(n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        print(b.parts.len(), b.xs, b.ts, b.n)
        more = copy(b)
        more.parts.append(Part(3, "x" + str(n)))
        more.xs.append(4)
        more.ts.append("t" + str(n))
        print(more.parts[0].name, more.xs, more.ts, b.parts.len(), b.xs.len(), b.ts.len())
    }
    err(e) => print(e)
}
""")
        self.outputs({1: "ok 1\n", 7: "0 [] [] 7\nx7 [4] [t7] 0 0 0\n"})

    def test_failure_carries_every_list_kind(self):
        self.source("""struct Part { int id; str name }
struct Bad { int code; list(int) at; list(double) w; list(str) names; list(Part) parts; list(bool) set }
int err(Bad | OutOfMemory) check(int n) {
    names = ["a" + str(n), "lit"]
    names.append("z" + str(n))
    if n > 3 { err(Bad(n, [n, 2, 3], [0.5, 1.5], names, [Part(1, "p" + str(n)), Part(n, "q")], [true, false])) }
    return n
}
n = read_int(stdin)
match check(n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        print(b.code, b.at, b.w, b.names, b.at.len(), b.set)
        for p in b.parts { print(p.id, p.name) }
    }
    err(e) => print(e)
}
""")
        self.outputs({2: "ok 2\n", 7: "7 [7, 2, 3] [0.5, 1.5] [a7, lit, z7] 3 [true, false]\n1 p7\n7 q\n"})
        self.identical_builds()

    def test_uncaught_failure_reports_its_lists(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(int) a; list(str) b; list(Part) c; list(list(int)) d; list(bool) e; list(double) f; str h }
int err(Bad | OutOfMemory) check(int n) {
    if n > 3 { err(Bad([n, 2], ["x" + str(n), "y"], [Part(1, "p")], [[1], [2]], [true, false], [0.5], "h")) }
    return n
}
print(check(read_int(stdin)))
""")
        self.uncaught(7, "err at line 4: Bad {a=[7, 2], b=[x7, y], c=[1 item], d=[[1], [2]], e=[true, false], "
                         "f=[0.5], h=h}\n")

    def test_plain_record_rows_use_native_outcome_packet(self):
        source = """struct Part { int id; double weight }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic check(int n) {
    list(Part) parts = [Part(n, 0.5), Part(n+1, 1.25)]
    if n > 0 { err(Bad(parts)) }
    return n
}
n = read_int(stdin)
match check(n) {
    ok(v) => print(v)
    err(Bad b) => {
        print(b.parts.len(), b.parts[0].id, b.parts[1].weight)
        for x in b.parts { print(x.id, x.weight) }
        more = copy(b)
        more.parts.append(Part(9, 2.5))
        print(b.parts.len(), more.parts.len(), more.parts[2].weight)
    }
    err(e) => print(e)
}
"""
        self.source(source)
        self.outputs({0: "0\n", 7: "2 7 1.25\n7 0.5\n8 1.25\n2 3 2.5\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        for helper in (b"rt_new_unique_rows", b"rt_push_unique_rows", b"rt_native_outcome_take_list"):
            self.assertIn(b"\n" + helper + b":", listing)
        for helper in (b"rt_copy", b"rt_rows_new", b"rt_rows_get"):
            self.assertNotIn(b"\n" + helper + b":", listing)
        self.identical_builds()
        self.source(source[:source.index("n = read_int")] + "print(check(read_int(stdin)))\n")
        self.uncaught(7, "err at line 5: Bad {parts=[2 items]}\n")

    def test_immutable_header_rows_keep_native_layout_across_outcomes(self):
        source = """struct Part { int id; str name; utf16 wide }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic work(int n) {
    LAYOUT list(Part) rows = [Part(n,"alpha",utf16("hé")), Part(n+1,"beta",utf16("友"))]
    if n>0 { err(Bad(rows)) }
    return n
}
n=read_int(stdin)
match work(n) {
    ok(v)=>print(v)
    err(Bad b)=> {
        for p in b.parts { print(p.id, p.name, p.wide) }
        other = copy(b)
        other.parts[0].name = "different"
        print(b.parts[0].name, other.parts[0].name)
    }
    err(e)=>print(e)
}
"""
        for layout in ("aos", "soa", "aosoa(8)"):
            self.source(source.replace("LAYOUT", layout))
            self.outputs({0: "0\n", 7: "7 alpha hé\n8 beta 友\nalpha different\n"})
            listing = self.command("build", "--asm", "--no-cache").stdout
            self.assertIn(b"\nrt_new_unique_rows:", listing)
            self.assertIn(b"\nrt_native_outcome_take_list:", listing)
            self.assertNotIn(b"\nrt_rows_new:", listing)
            self.assertNotIn(b"\nrt_copy:", listing)
            self.identical_builds()

    def test_owned_row_headers_move_clone_and_report_without_retaining(self):
        source = """struct Part { int id; str name }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic work(int n) {
    LAYOUT list(Part) rows=[Part(n,"x"+str(n)), Part(n+1,"literal")]
    if n>0 { err(Bad(rows)) }
    return n
}
n=read_int(stdin)
match work(n) {
    ok(v)=>print(v)
    err(Bad b)=> {
        more=copy(b)
        for p in more.parts { print(p.id, p.name) }
        print(b.parts[0].name)
    }
    err(e)=>print(e)
}
"""
        for layout in ("aos","soa","aosoa(8)"):
            self.source(source.replace("LAYOUT",layout))
            self.outputs({0: "0\n", 7: "7 x7\n8 literal\nx7\n"})
            listing=self.command("build","--asm","--no-cache").stdout
            for helper in (b"rt_new_native_header_rows",b"rt_native_outcome_take_header_rows",b"rt_clone_native_header_rows"):
                self.assertIn(b"\n"+helper+b":",listing)
            for helper in (b"rt_copy",b"rt_rows_new",b"rt_rows_get"):
                self.assertNotIn(b"\n"+helper+b":",listing)
            self.identical_builds()
        self.source(source[:source.index("n=read_int")].replace("LAYOUT","aos")+"print(work(read_int(stdin)))\n")
        self.uncaught(7,"err at line 5: Bad {parts=[2 items]}\n")

    def test_owned_header_rows_release_across_real_and_simulated_workers(self):
        self.source("""#import <thread>
struct Part { int id; str name }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic work(int n) {
    list(Part) rows=[Part(n,"x"+str(n)),Part(n+1,"literal")]
    if n>0 { err(Bad(rows)) }
    return n
}
void err panic run(int n) {
    t=thread.start(work,n)
    match thread.join(t) {
        ok(v)=>assert n==0 && v==0
        err(Bad b)=> {
            assert b.parts.len()==2
            assert b.parts[0].name=="x7"
            assert b.parts[1].name=="literal"
        }
        err(_)=>assert false
    }
}
test "real" { run(0); run(7) }
test "simulated" (sched=Sim(threads=2)) { run(0); run(7) }
""")
        result=self.command("test")
        self.assertIn(b"PASS real",result.stdout)
        self.assertIn(b"PASS simulated",result.stdout)

    def test_owned_header_rows_reclaim_every_iteration(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic work(int n) {
    list(Part) rows=[Part(n,"x"+str(n)),Part(n+1,"literal")]
    if n>0 { err(Bad(rows)) }
    return n
}
long err panic run(int n) heap(32768) {
    long total=0
    for i in 0..n {
        match work(7) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.parts[0].name.len()
            err(e)=>panic(e)
        }
    }
    return total
}
print(run(read_int(stdin)))
""")
        self.outputs({0:"2\n",100000:"200002\n"})

    def test_plain_record_failure_crosses_worker_boundary(self):
        self.source("""#import <thread>
struct Part { int id; double weight }
struct Bad { list(Part) parts }
noinline int err(Bad | OutOfMemory) panic work(int n) {
    list(Part) parts = [Part(n, 0.5), Part(n+1, 1.25)]
    if n > 0 { err(Bad(parts)) }
    return n
}
void err panic run(int n) {
    t = thread.start(work,n)
    match thread.join(t) {
        ok(v) => assert n == 0 && v == 0
        err(Bad b) => {
            assert b.parts.len() == 2
            assert b.parts[0].id == n
            assert b.parts[1].weight == 1.25
        }
        err(_) => assert false
    }
}
test "real" { run(0); run(7) }
test "simulated" (sched=Sim(threads=2)) { run(0); run(7) }
""")
        result = self.command("test")
        self.assertIn(b"PASS real", result.stdout)
        self.assertIn(b"PASS simulated", result.stdout)

    def test_list_built_in_a_loop(self):
        self.source("""struct Bad { list(int) seen; int at }
find(int n, int stop) {
    list(int) seen = []
    total = 0
    for i in 0..n {
        seen.append(i * i)
        total += seen[i]
        if total > stop { err(Bad(seen, i)) }
    }
    return total
}
n = read_int(stdin)
sum = 0
for k in 0..n {
    match find(k + 3, n * 2) {
        ok(v) => sum += v
        err(Bad b) => {
            for x in b.seen { sum += x }
            sum += b.at * 1000
        }
        err(e) => print(e)
        panic(p) => print(p)
    }
}
print(sum)
""")

        def expected(n):
            total = 0
            for k in range(n + 1):
                partial = 0
                for i in range(k + 4):
                    partial += i * i
                    if partial > n * 2:
                        partial += i * 1000
                        break
                total += partial
            return f"{total}\n"
        self.outputs({n: expected(n) for n in (0, 2, 7, 20)})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.identical_builds()

    def test_payload_does_not_share_later_edits(self):
        source = """struct Bad { list(int) at }
int err(Bad | OutOfMemory) check(list(int) xs, int n) {
    if n > 3 { err(Bad(xs)) }
    return n
}
n = read_int(stdin)
xs = [n, 2, 3]
xs.append(9)
match check(copy(xs), n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        edited = copy(b)
        edited.at.append(1)
        xs[1] = 50
        print(b.at, xs, edited.at)
    }
    err(e) => print(e)
}
xs.append(10)
print(xs)
"""
        self.source(source)
        self.outputs({2: "ok 2\n[2, 2, 3, 9, 10]\n",
                      7: "[7, 2, 3, 9] [7, 50, 3, 9] [7, 2, 3, 9, 1]\n[7, 50, 3, 9, 10]\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_packed:", listing)
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.identical_builds()
        self.source(source.replace("check(copy(xs), n)", "check(xs, n)"))
        self.command("build", status=1)

    def test_list_after_large_scalar_prefix(self):
        def program(before):
            fields = "".join(f"long long a{j}; " for j in range(before))
            values = "".join("1, " for _ in range(before))
            return (f"struct Deep {{ {fields}list(int) xs }}\n"
                    "int err(Deep) check(Deep d, int n) {\n    if n > 3 { err(d) }\n    return n\n}\n"
                    f'n = read_int(stdin)\nprint(match check(Deep({values}[n, 2]), n) '
                    "{ ok(v) => [v] err(Deep d) => d.xs })\n")
        self.source(program(47))
        self.outputs({1: "[1]\n", 7: "[7, 2]\n"})
        for before in (48, 60):
            self.source(program(before))
            self.outputs({1: "[1]\n", 7: "[7, 2]\n"})

    def test_taken_list_keeps_owner_until_frame_entry_succeeds(self):
        source = """struct Bad { list(int) at; int n }
noinline int err(Bad | OutOfMemory) panic check(list(int) xs,int n) stack(64) {
    if n>0 { return err(Bad(xs,n)) }
    return n
}
int err panic run(int value) heap(32768) {
    xs=[value,2,3]
    total=0
    for n in 0..2000 {
        match check(copy(xs),n) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.at.len()
            err(_)=>total+=100
            panic(_)=>total+=xs.len()
        }
    }
    print(total,xs)
    return 0
}
print(run(read_int(stdin)))
"""
        self.source(source)
        self.outputs({9: "6003 [9, 2, 3]\n0\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_packed:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.identical_builds()
        self.source(source.replace(" stack(64)", ""))
        self.outputs({9: "6000 [9, 2, 3]\n0\n"})
        self.identical_builds()

    def test_copy_without_memory_reports_exhaustion_and_leaks_nothing(self):
        self.source("""struct Bad { list(int) a; list(int) b; str why }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(int) ys, int n) heap(4096) {
    if n > 3 { err(Bad(copy(xs[1:]), copy(ys[1:]), "copied")) }
    return n
}
n = read_int(stdin)
list(int) small = [n, 2, 3]
list(int) large = [n]
for i in 1..5000 { large.append(i) }
for round in 0..2 {
    match check(small, small, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.a, b.b, b.why)
        err(e) => print(e)
        panic(p) => print(p)
    }
    match check(small, large, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.a, b.b.len(), b.why)
        err(e) => print(e)
        panic(p) => print(p)
    }
}
""")
        self.outputs({1: "ok 1\nok 1\n" * 3, 7: "[2, 3] [2, 3] copied\nOutOfMemory\n" * 3})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_span:", listing)
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.identical_builds()

    def test_unsupported_elements_are_rejected(self):
        for field in ("dict(str, int)", "set(int)", "list(str_view)", "str_view"):
            with self.subTest(field=field):
                self.reject(f"struct Bad {{ {field} held; int n }}\n"
                            "int err(Bad) check(Bad b) {\n    if b.n > 3 { err(b) }\n    return b.n\n}\n",
                            "typed outcome field has incompatible or unproven string lifetimes" if field == "str_view"
                            else "native outcome payload outside supported records on this target")

    def test_failure_caught_in_its_own_function(self):
        source = """struct Bad { list(int) seen; str s }
work(int n) {
    xs = [n, 2]
    text = "t" + str(n)
    b = Bad(xs, text)
    return match (err(b) if n > 3 else n) {
        ok(v) => v
        err(Bad c) => c.seen.len() + c.s.len() * 10 + xs[0] * 100 + b.seen[1] * 1000
        err(e) => -1
    }
}
print(work(read_int(stdin)))
"""
        self.source(source)
        self.outputs({1: "1\n", 7: "2722\n"})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_drop_unique_packed:", listing)
        self.assertNotIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

        self.source(source.replace("print(work(read_int(stdin)))", """test "all" {
    print(work(1))
    print(work(7))
}"""))
        self.assertEqual(self.command("test").stdout, b"1\n2722\nPASS all\n")
        self.assertIn(b"1\n2722\nPASS all\n", self.command("cover").stdout)

        # The last use of xs precedes the last use of b.seen in the
        # failure arm. A panic between them must release the same
        # deferred owner rather than leak it or create a hidden copy.
        panic_loop = source.replace("work(int n) {", "work(int n, int index) {").replace("b.seen[1]", "b.seen[index]")
        panic_loop = panic_loop.replace("print(work(read_int(stdin)))", """int err panic run(int n) heap(65536) {
    total=0
    for k in 0..n {
        match work(7,k%3) {
            ok(v)=>total+=v
            panic(_)=>total+=1
            err(_)=>total-=1000
        }
    }
    return total
}
print(run(read_int(stdin)))""")
        self.source(panic_loop)
        self.outputs({30000: "104457722\n"})


    def test_reordered_rows_rethrow_and_discard(self):
        self.source("""struct Bad { list(int) a; list(str) b }
struct Odd { str a; list(int) b }
int err(Odd | Bad | OutOfMemory) first(int n) {
    if n > 5 { err(Odd("t" + str(n), [n])) }
    if n > 3 { err(Bad([n, 2], ["x" + str(n), "y"])) }
    return n
}
int err(OutOfMemory | Bad | Odd) second(int n) { return first(n) }
int err(Bad | Odd | OutOfMemory) third(int n) {
    match second(n) {
        ok(v) => return v
        err(Odd o) => {
            b = copy(o.b)
            b.append(5)
            err(Bad(b, [o.a]))
        }
    }
}
n = read_int(stdin)
match third(n) {
    ok(v) => print("ok", v)
    err(Bad b) => print("bad", b.a, b.b)
    err(Odd o) => print("odd", o.a, o.b)
    err(e) => print(e)
}
total = 0
for i in 0..n { match second(i) { ok(v) => total += v err(Bad _) => total += 100 err(_) => total += 1000 } }
print(total)
match second(n) { ok(v) => print(v) _ => print("other") }
""")
        self.outputs({2: "ok 2\n3\n2\n", 4: "bad [4, 2] [x4, y]\n106\nother\n",
                      7: "bad [7, 5] [t7]\n2206\nother\n"})
        report = self.command("layout").stdout.decode()
        self.assertIn("err(Bad)   tag 0x8000   32 payload bytes   alignment 8", report)
        self.assertIn("err(Odd)   tag 0x8001   24 payload bytes   alignment 8", report)


    def test_fixed_literal_header_position_survives_failure_and_alias_reads(self):
        source = """struct Bad { list(str) names; int at }
noinline int err(Bad|OutOfMemory) fail(int n) {
    if n>3 {
        names=[f"x{n}","literal",f"z{n}"]
        err(Bad(names,n))
    }
    return n
}
n=read_int(stdin)
match fail(n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.names,b.names.len(),b.at)
    err(e)=>print(e)
}
"""
        self.source(source)
        self.outputs({2:"ok 2\n",7:"[x7, literal, z7] 3 7\n"})
        listing=self.command("build","--asm").stdout
        for helper in (b"rt_drop_header_list_except", b"rt_native_outcome_take_header_list_except",
                       b"rt_release_reason_pattern_header_native_only"):
            self.assertIn(b"\n"+helper+b":",listing)
        self.assertNotIn(b"\nrt_copy:",listing)
        self.identical_builds()
        body=source.split("n=read_int(stdin)")[0]
        self.source(body+"print(fail(read_int(stdin)))\n")
        self.uncaught(7,"err at line 5: Bad {names=[x7, literal, z7], at=7}\n")
        self.source(body+"""int err panic run(int n) heap(65536) {
    total=0
    for i in 0..n {
        match fail(i%8) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.names.len()+b.at
            err(_)=>total-=1000000
        }
    }
    return total
}
print(run(read_int(stdin)))
""")
        self.outputs({60000:"300000\n"})
        self.source("#from <sched> import Scheduler\n"+body+"""void err panic observe(int n) {
    t=spawn fail(n)
    match await t {
        ok(v)=>print("ok",v)
        err(Bad b)=>{
            assert b.names.len()==3
            assert b.at==n
            print(b.names,b.names.len(),b.at)
        }
        err(e)=>assert false
        panic(p)=>assert false
    }
}
test "simulated" (sched=Sim(threads=2)) { observe(2); observe(7) }
test "real" (sched=Scheduler(threads=2)) { observe(2); observe(7) }
""")
        result=self.command("test").stdout
        self.assertIn(b"PASS simulated",result)
        self.assertIn(b"ok 2\n[x7, literal, z7] 3 7\nPASS real",result)
