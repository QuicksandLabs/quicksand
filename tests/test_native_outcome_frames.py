from test_native_thread_outcomes import OutcomeCase

class NativeOutcomeFrames(OutcomeCase):

    transaction = """struct Bad { int code; str why }
linear(commit, fail=rollback) struct Tx { int id; str name }
commit(Tx t) {
    id, name = destruct t
    print("commit", id, name)
}
rollback(Tx t) {
    id, name = destruct t
    match print("rollback", CLEANUP, name) { err(_) => {} }
}
"""

    def test_ended_values_are_not_cleaned_up_again(self):
        self.source(self.transaction.replace("CLEANUP", "id") + """use(int n) {
    t = Tx(n, "t" + str(n))
    if n > 5 {
        commit(t)
        err(Bad(n, "late"))
    }
    if n > 3 { err(Bad(n, "early")) }
    commit(t)
    return n
}
n = read_int(stdin)
match use(n) { ok(v) => print("ok", v) err(Bad b) => print(b.code, b.why) err(e) => print(e) }
""")
        self.outputs({1: "commit 1 t1\nok 1\n", 4: "rollback 4 t4\n4 early\n", 7: "commit 7 t7\n7 late\n"})

    def test_unrolled_loop_raises_with_owned_payload(self):
        self.source("""struct Bad { int at; str why; list(int) seen }
find(list(int) xs, int limit) {
    total = 0
    unroll(3) for x in xs {
        total += x
        if total > limit { err(Bad(x, "x" + str(total), [total, x])) }
    }
    return total
}
n = read_int(stdin)
xs = [1, 2, 3, 4, 5, 6, 7]
match find(xs, n) { ok(v) => print("ok", v) err(Bad b) => print(b.at, b.why, b.seen) err(e) => print(e) panic(p) => print(p) }
print(find(xs, n))
""")
        self.outputs({100: "ok 28\n28\n"})
        result = self.command("run", stdin=b"5\n", status=1)
        self.assertEqual((result.stdout, result.stderr),
                         (b"3 x6 [6, 3]\n", b"err at line 6: Bad {at=3, why=x6, seen=[6, 3]}\n"))
        self.identical_builds()

    def test_peeled_loop_catches_each_copy(self):
        self.source("""struct Bad { int at; str why }
leaf(int x, int limit) {
    if x > limit { err(Bad(x, "leaf" + str(x))) }
    return x
}
find(list(int) xs, int limit) {
    total = 0
    peel(2) unroll(2) for x in xs {
        total += match leaf(x, limit) { ok(v) => v err(Bad b) => b.why.len() * 100 + b.at err(e) => 0 }
    }
    return total
}
n = read_int(stdin)
print(find([1, 2, 3, 4, 5, 6, 7], n))
""")

        def expected(limit):
            return sum(x if x <= limit else 500 + x for x in range(1, 8))
        self.outputs({n: f"{expected(n)}\n" for n in (0, 2, 5, 100)})

    def test_unswitched_loop_raises_from_both_sides(self):
        self.source("""struct Bad { int at; str why }
find(int n, bool b) {
    total = 0
    unswitch(b) unroll(2) for i in 0..n {
        if b { total += i } else { total += i * 2 }
        if total > 9 { err(Bad(i, "t" + str(total))) }
    }
    return total
}
n = read_int(stdin)
for b in [true, false] {
    match find(n, b) { ok(v) => print("ok", v) err(Bad e) => print(e.at, e.why) err(e) => print(e) panic(p) => print(p) }
}
""")
        self.outputs({2: "ok 3\nok 6\n", 3: "ok 6\n3 t12\n", 5: "4 t10\n3 t12\n"})
