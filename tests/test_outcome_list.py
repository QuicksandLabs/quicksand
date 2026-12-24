from test_outcome_text import OutcomeCase


class OutcomeList(OutcomeCase):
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

    def test_payload_does_not_share_later_edits(self):
        self.source("""struct Bad { list(int) at }
int err(Bad | OutOfMemory) check(list(int) xs, int n) {
    if n > 3 { err(Bad(xs)) }
    return n
}
n = read_int(stdin)
xs = [n, 2, 3]
xs.append(9)
match check(xs, n) {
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
""")
        self.outputs({2: "ok 2\n[2, 2, 3, 9, 10]\n",
                      7: "[7, 2, 3, 9] [7, 50, 3, 9] [7, 2, 3, 9, 1]\n[7, 50, 3, 9, 10]\n"})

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

    def test_failure_caught_in_its_own_function(self):
        self.source("""struct Bad { list(int) seen; str s }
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
""")
        self.outputs({1: "1\n", 7: "2722\n"})

    def test_uncaught_failure_reports_its_lists(self):
        self.source("""struct Part { int id; str name }
struct Bad { list(int) a; list(str) b; list(Part) c; list(list(int)) d; list(bool) e; list(double) f; str h }
int err(Bad | OutOfMemory) check(int n) {
    if n > 3 { err(Bad([n, 2], ["x" + str(n), "y"], [Part(1, "p")], [[1], [2]], [true, false], [0.5], "h")) }
    return n
}
print(check(read_int(stdin)))
""")
        self.uncaught(7, "err at line 4: Bad {a=[7, 2], b=[x7, y], c=[1 item], d=[2 items], e=[true, false], "
                         "f=[0.5], h=h}\n")

    def test_copy_without_memory_reports_exhaustion_and_leaks_nothing(self):
        self.source("""struct Bad { list(int) a; list(int) b; str why }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(int) ys, int n) heap(4096) {
    if n > 3 { err(Bad(xs[1:], ys[1:], "copied")) }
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

    def test_list_position_limit(self):
        def program(before):
            fields = "".join(f"long long a{j}; " for j in range(before))
            values = "".join("1, " for _ in range(before))
            return (f"struct Deep {{ {fields}list(int) xs }}\n"
                    "int err(Deep) check(Deep d, int n) {\n    if n > 3 { err(d) }\n    return n\n}\n"
                    f'n = read_int(stdin)\nprint(match check(Deep({values}[n, 2]), n) '
                    "{ ok(v) => [v] err(Deep d) => d.xs })\n")
        self.source(program(47))
        self.outputs({1: "[1]\n", 7: "[7, 2]\n"})
        self.reject(program(48), "text or a list in failure 'Deep' lies past its first 384 bytes")

    def test_unsupported_elements_are_rejected(self):
        for field in ("dict(str, int)", "set(int)", "list(str_view)", "str_view"):
            with self.subTest(field=field):
                self.reject(f"struct Bad {{ {field} held; int n }}\n"
                            "int err(Bad) check(Bad b) {\n    if b.n > 3 { err(b) }\n    return b.n\n}\n",
                            "native outcome payload outside plain records")
