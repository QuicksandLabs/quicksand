from support import CompilerCase


CELL = """
struct Cell {
    int x
    increment() { x++ }
    add(int n) { this.x += n; return x }
    twice() { this.increment(); this.increment() }
}
"""


class ReceiverMethods(CompilerCase):
    def test_bare_and_value_returns(self):
        self.output(CELL + """
c = Cell(3)
c.increment()
previous = c.add(8)
c.twice()
print(previous, c.x)
""", "12 14\n")

    def test_inferred_typed_returns_and_branch_merging(self):
        self.output("""
class Pair {
    int a
    int b
    change(bool left) {
        if left { a++; return (uint8)3 }
        b++
        return 4
    }
}
p = Pair(0, 0)
a = p.change(false)
b = p.change(true)
print(a, b, p)
""", "4 3 Pair(a=1, b=1)\n")

    def test_named_tuple_after_mutation(self):
        self.output("""
class Counter {
    int value
    (int first, int last) panic inc(int n) { first = value; value += n; last = value }
}
x = Counter(1)
(a, b) = x.inc(3)
print(a, b, x.value)
""", "1 4 4\n")

    def test_user_return_and_managed_receiver(self):
        self.output("""
class Bag {
    list(str) values
    add(str v) { values.append(v); return values }
}
bag = Bag(["a"])
first = bag.add("b")
bag.add("c")
print(first, bag.values)
""", "[a, b] [a, b, c]\n")

    def test_nested_qualified_and_unqualified_calls(self):
        self.output(CELL + """
class Outer {
    Cell inner
    change() { inner.twice(); return this.inner.add(10) }
}
a = Outer(Cell(1))
print(a.change())
print(a.inner.add(2))
print(a.inner.x)
""", "13\n15\n15\n")

    def test_generic_constructor_and_inferred_storage(self):
        self.output("""
generic T
class Deque {
    list(T) values
    int capacity
    Deque(int capacity = 0) { values = []; this.capacity = capacity }
    push(T item) { values.append(item) }
    pop() { return values.pop() }
}
q = Deque(capacity=4)
q.push(12)
q.push(5)
p = q.pop()
s = Deque()
s.push("ok")
print(q.values, p, q.capacity, s.values)
""", "[12] 5 4 [ok]\n")

    def test_recursive_updates_follow_both_calls(self):
        self.output("""
class Counter {
    int value
    int panic descend(int n) {
        if n > 0 { return this.step(n-1) }
        value++
        return value
    }
    int panic step(int n) { return this.descend(n) }
}
c = Counter(1)
n = c.step(3)
print(n, c.value)
""", "2 2\n")

    def test_rows_and_iteration_commit_in_place(self):
        self.output(CELL + """
v = [Cell(1), Cell(2)]
v[0].twice()
for x in v { x.add(1) }
print(v[0].x, v[1].x)
""", "4 3\n")

    def test_argument_is_an_independent_value(self):
        self.output(CELL + """
change(Cell c) { c.increment(); return c }
x = Cell(1)
y = change(x)
print(x.x, y.x)
""", "1 2\n")

    def test_read_only_methods_accept_temporaries_and_immutable_values(self):
        self.output("""
class A {
    int x
    read() { return x }
    access() { return this.read() }
}
let a = A(3)
print(a.access(), A(4).read())
""", "3 4\n")

    def test_read_only_targets_are_rejected(self):
        for source, message in [
            ("let c = Cell(5)\nc.increment()", "immutable"),
            ("Cell(1).twice()", "named receiver"),
            ("let cells = [Cell(5)]\ncells[0].increment()", "immutable"),
            ("let cells = [Cell(5)]\nfor c in cells { c.increment() }", "immutable"),
        ]:
            with self.subTest(source=source):
                self.reject(CELL + source, message)

    def test_err_and_none_preserve_the_entire_receiver(self):
        self.output("""
class Bag {
    list(str) items
    int size
    push(str value, int mode) {
        items.append(value)
        size++
        if mode == 1 { err("full") }
        if mode == 2 { return none }
        return size
    }
}
b = Bag(["a"], 1)
match b.push("b", 1) { err(e) => print(e, b.items, b.size) none => {} }
match b.push("c", 2) { err(_) => {} none => print(b.items, b.size) }
print(b.push("d", 0))
print(b.items, b.size)
""", "full [a] 1\n[a] 1\n2\n[a, d] 2\n")

    def test_panic_moves_receiver_and_aliases(self):
        source = """
class Account {
    list(int) balances
    charge() { balances.append(-1); panic("failed") }
}
a = Account([4])
b = a
"""
        for statement in [
            "match b.charge() { panic(_) => print(b) }",
            "match b.charge() { panic(_) => print(a) }",
            "match b.charge() { panic(_) => {} }\nprint(b)",
            "match b.charge() { panic(_) => {} }\nprint(a)",
        ]:
            with self.subTest(statement=statement):
                self.reject(source + statement, "moved")
        self.output(source + """
match b.charge() { panic(_) => b = Account([9]) }
print(b.balances)
""", "[9]\n")

    def test_group_borrow_across_mutation(self):
        source = """
struct User { list(int) ids; add(int n) { ids.append(n) } }
user = User([1])
"""
        self.reject(source + "other = user\nother.add(2)\nprint(user)", "moved")
        self.output(source + "other = copy(user)\nother.add(2)\nprint(user.ids, other.ids)", "[1] [1, 2]\n")
        self.reject(CELL + "c = Cell(4)\nc.add(c.add(3))", "evaluating its arguments")

    def test_invariants_on_exit_and_observation(self):
        source = """
class Span {
    int start
    int end
    invariant start <= end
    shift(int n) { start += n; end += n }
    invalid(int n) { start += n; return end }
    observed(int n) { start += n; print(this); end += n }
}
r = Span(0, 1)
"""
        self.output(source + "r.shift(7)\nprint(r)", "Span(start=7, end=8)\n")
        self.fails(source + "r.invalid(7)", "InvariantFailed")
        self.source(source + "r.observed(7)")
        result = self.command("run", status=1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"InvariantFailed", result.stderr)

    def test_source_order_of_arguments_fields_and_returns(self):
        self.output("""
class Counter {
    int n
    add(int x) { n += x; return n }
    advance() { n++; return this }
    prior() { return n + this.add(1) }
}
digits(int a, int b, int c) { return a*100+b*10+c }
c = Counter(4)
print(c.n, c.add(1), c.n)
print(digits(c.n, c.add(1), c.n))
print(c == c.advance())
print([c.n, c.add(1), c.n])
print(c.prior())
if c.n < c.add(1) { print(c.n) }
c.n += c.add(1)
print(c.n)
""", "4 5 5\n566\nfalse\n[7, 8, 8]\n17\n10\n21\n")
        self.output("""
class Label { str text; update() { text = "new"; return text } }
x = Label("old")
print(x.text, x.update(), x.text)
""", "old new new\n")

    def test_derived_receivers_preserve_subclass_state_and_validate(self):
        source = """
class Counter { int value; inc() { value++ } }
class Limited extends Counter { int limit; invariant value <= limit }
b = Limited(2, 3)
b.inc()
"""
        self.output(source + "print(b)", "Limited(value=3, limit=3)\n")
        self.fails(source + "b.inc()", "InvariantFailed")

    def test_projected_row_receivers_and_destructuring(self):
        self.output(CELL + """
class Outer { Cell inner }
xs = [Outer(Cell(4)), Outer(Cell(1))]
xs[0].inner.increment()
for p in xs { p.inner.increment() }
items = [(Cell(4), false)]
for p, flag in items { if !flag { p.twice() } }
print(xs[0].inner.x, xs[1].inner.x, items[0].0.x)
""", "6 2 6\n")

    def test_row_invariant_restored_before_exposure(self):
        source = CELL + """
class Holder { Cell c; int max; invariant c.x <= max }
xs = [Holder(Cell(4), 4)]
"""
        self.fails(source + "xs[0].c.increment()", "InvariantFailed")
        self.fails(source + "for h in xs { h.c.increment() }", "InvariantFailed")

    def test_row_address_resolved_once(self):
        self.output(CELL + """
choose() { print("index"); return 1 }
argument() { print("argument"); return 7 }
v = [Cell(4), Cell(6)]
print(v[choose()].add(argument()))
print(v[1].x)
""", "index\nargument\n13\n13\n")

    def test_nested_array_and_generic_rows(self):
        self.output("""
generic T
class Tile { T data[3]; write(int i, T n) { data[i] = n } }
x = Tile(int)([1, 2, 3])
x.write(1, 9)
xs = [x, x]
xs[1].write(0, 7)
print(x.data, xs[0].data, xs[1].data)
""", "[1, 9, 3] [1, 9, 3] [7, 9, 3]\n")

    def test_method_aliases_cannot_bypass_a_borrow(self):
        for expression in ("this.ids", "ids"):
            with self.subTest(expression=expression):
                self.reject("""
class Pool {
    int offset
    list(int) ids
    change() { temp = FIELD; temp.append(7) }
}
x = Pool(0, [4])
x.change()
""".replace("FIELD", expression), "moved")
        source = """
class Pool { list(int) ids; take(Pool other) { ids.append(other.ids.len()) } }
x = Pool([4])
"""
        self.reject(source + "x.take(x)", "aliases the mutating receiver")
        self.reject(source + "y = x\nx.take(y)", "moved")
        self.output(source + "x.take(copy(x))\nprint(x.ids)", "[4, 1]\n")
        self.output(source.replace("take(Pool", "take(copy Pool") + "x.take(x)\nprint(x.ids)", "[4, 1]\n")

    def test_precondition_and_frame_entry_preserve_old_owners(self):
        source = """
class Buffer { list(int) values; push(int n) CHECK { values.append(n) } }
b = Buffer([2, 3, 4])
old = b.values[:]
match b.push(0) { panic(e) => print(e, old) }
"""
        self.output(source.replace("CHECK", "requires n > 0"), "PreconditionFailed [2, 3, 4]\n")
        self.output(source.replace("CHECK", "stack(1)"), "StackOverflow [2, 3, 4]\n")

    def test_unique_argument_reuses_capacity_and_live_slice_forces_copy(self):
        source = """
class Buffer { list(int) values; push(int n) heap(0) { values.append(n) } }
b = Buffer([2, 3, 4])
b.values.pop()
"""
        self.output(source + "b.push(9)\nprint(b.values)", "[2, 3, 9]\n")
        self.fails(source + "old = b.values[:]\nb.push(9)\nprint(old)", "OutOfMemory", "err")

    def test_inline_and_normal_rollback_and_owner_cleanup(self):
        for prefix in ("", "inline "):
            source = """
class Buffer {
    list(str) values
    MODEpush(str item) { values.append(item); if item=="reject" { err("bad") } }
}
run() heap(4096) {
    b = Buffer(["base"])
    for i in 1..2000 {
        match b.push("reject") { err(_) => assert b.values.len() == 1 }
    }
    b.push("accepted")
    print(b.values)
}
run()
"""
            with self.subTest(prefix=prefix):
                self.output(source.replace("MODE", prefix), "[base, accepted]\n")

    def test_stack_protected_inlined_and_outlined_appends(self):
        for prefix in ("", "inline "):
            source = """
class Buffer { list(int) values; MODEpush(int n) { values.append(n) } }
run() {
    b = Buffer([2, 3, 4])
    b.values.pop()
    b.push(8)
    print(b.values)
}
run()
"""
            with self.subTest(prefix=prefix):
                self.output(source.replace("MODE", prefix), "[2, 3, 8]\n")
                generated = self.command("build", "--asm").stdout
                if not prefix:
                    self.assertIn(b"<rt_take_arguments>", generated)

    def test_task_and_thread_value_boundaries(self):
        self.output("""
class Buffer { list(str) values; push(str n) { values.append(n) } }
worker(Buffer b, str id) { b.push(id); return b }
apply (sched = Scheduler()) {
    b = Buffer(["source"])
    t = spawn worker(b, "task")
    w = thread.start(worker, b, "thread")
    a = await t
    c = join(w)
    print(b.values, a.values, c.values)
}
""", "[source] [source, task] [source, thread]\n")

    def test_read_only_view_and_tail_position(self):
        self.reject("""
interface Counter { int panic inc() }
class A { int v; int panic inc() { v++; return v } }
step(dyn Counter c) { return c.inc() }
x = A(1)
print(step(x))
""", "immutable binding")
        self.reject("""
class C {
    int x
    mutating() { x++; become this.read() }
    read() { return x }
}
c = C(4)
print(c.mutating())
""", "cannot bypass receiver")

    def test_recovery_preserves_shared_receivers_until_commit(self):
        source = """
class Buffer {
    list(int) ids
    add(int n) {
        ids.append(n)
        if n == 0 { err("no") }
        if n == 1 { return none }
        return ids.len()
    }
}
a = Buffer([1])
b = a
"""
        for body in (
            "match b.add(2) { ok(n) => print(n, a) err(_) => {} none => {} }",
            "match b.add(2) { err(_) => print(a) none => print(a) }\nprint(a)",
        ):
            with self.subTest(body=body):
                self.reject(source + body, "moved")
        for value in ("0", "1"):
            with self.subTest(value=value):
                self.output(source + """
match b.add(VALUE) {
    ok(n) => print(n, b)
    err(_) => print(a.ids, b.ids)
    none => print(a.ids, b.ids)
}
""".replace("VALUE", value), "[1] [1]\n")

    def test_rest_arguments_obey_receiver_borrows(self):
        source = """
class Buffer {
    list(int) values
    push(int ...xs) { values.extend(xs) }
    gather(...args) { values.extend(args.0) }
    named(..kw opts) { values.extend(opts.ids) }
}
b = Buffer([1, 2])
"""
        for call in ("b.push(...ARG)", "b.gather(ARG)", "b.named(ids=ARG)"):
            with self.subTest(call=call):
                self.reject(source + call.replace("ARG", "b.values"), "aliases the mutating receiver")
                self.output(source + call.replace("ARG", "copy(b.values)") + "\nprint(b.values)", "[1, 2, 1, 2]\n")
        self.output(source + "b.push(0, ...b.values)\nprint(b.values)", "[1, 2, 0, 1, 2]\n")

    def test_local_method_returns_preserve_stack_arrays(self):
        for annotation in ("", "inline "):
            with self.subTest(annotation=annotation):
                self.output("""
struct Tile { int xs[3]; MODEupdate(int n) { xs[0] = n; return xs[0] } }
struct Holder { Tile tile; forward(int n) { return tile.update(n) } }
run() heap(0) {
    h = Holder(Tile([1, 2, 3]))
    for i in 1..200 { value = h.forward(i); assert value == i }
    print(h.tile.xs)
}
run()
""".replace("MODE", annotation), "[200, 2, 3]\n")
                self.assertIn(b"inline stack storage", self.command("lower").stdout)

    def test_reaching_an_escaping_target_materializes_fixed_fields(self):
        source = """
struct Tile { int xs[3]; update(int n) { xs[0] = n } }
worker(Tile t) { return t.xs }
run() {
    t = Tile([1, 2, 3])
    t.update(9)
    return VALUE
}
v = run()
print(RESULT)
"""
        for value, result in (("t", "v.xs"), ("t.xs[:]", "v"), ("thread.start(worker, t)", "join(v)")):
            with self.subTest(value=value):
                self.output(source.replace("VALUE", value).replace("RESULT", result), "[9, 2, 3]\n")
                self.assertIn(b"escaping heap storage", self.command("lower").stdout)

    def test_mutation_summary_changes_rebuild_all_consumers(self):
        for body, expected in (("", 1), ("x++", 2), ("x += 3", 4), ("", 1)):
            with self.subTest(body=body):
                self.source("""
class Cell { int x; sample() { BODY; return x } }
collect(Cell c) { old = c.x; new = c.sample(); return (old, new, c.x) }
print(collect(Cell(1)))
""".replace("BODY;", body + ";" if body else ""))
                self.command("build", "-j4")
                executable = (self.work / "main").read_bytes()
                self.assertEqual(self.command("run").stdout, f"(1, {expected}, {expected})\n".encode())
                self.command("build", "-j1", "--no-cache")
                self.assertEqual((self.work / "main").read_bytes(), executable)
