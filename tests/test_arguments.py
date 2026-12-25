from support import CompilerCase


class VariableArguments(CompilerCase):
    def test_heterogeneous_and_empty_shapes(self):
        self.output("""
show(...args) { print(args, args.len(), ...args) }
show(1, 2, "hello")
show()
show(false)
""", "(1, 2, hello) 3 1 2 hello\n() 0\n(false,) 1 false\n")
        hints = self.command("hints").stdout
        for shape in [b"show((int, int, str))", b"show((bool))", b"show(())"]:
            self.assertIn(shape, hints)

    def test_positional_spreads_mix_in_source_order(self):
        self.output("""
value(int x) { print(x); return x }
make() { print("pair"); return 2, 3 }
show(int a, int b, int c, int d) { print(a, b, c, d) }
show(value(1), ...make(), value(4))
""", "1\npair\n4\n1 2 3 4\n")

    def test_forward_heterogeneous_tuple(self):
        self.output("""
pack(...args) { return args }
relay(...args) { return pack(...args) }
print(relay(), relay(8), relay(1, "x", [2]))
""", "() (8,) (1, x, [2])\n")

    def test_spread_to_fixed_parameters_and_fields(self):
        self.output("""
struct Point { int x; int y }
show(int x, int y) { print(x, y) }
pair = (x=3, y=4)
show(...pair)
show(...pair, x=7)
show(...(5, 6))
print(Point(...pair, y=9), Point(...(1,2)))
""", "3 4\n7 4\n5 6\nPoint(x=3, y=9) Point(x=1, y=2)\n")

    def test_keyword_rest_absence_and_override(self):
        self.output("""
get(str url, ..kw opts) {
    print(url, opts, opts.timeout ?? 30, opts.retries ?? 1)
}
get("a", timeout=5, retries=2)
get("b")
get("c", retries=4)
defaults = (timeout=3, retries=0)
get("d", ...defaults, timeout=9)
""", "a (timeout=5, retries=2) 5 2\nb () 30 1\nc (retries=4,) 30 4\nd (timeout=9, retries=0) 9 0\n")

    def test_keyword_defaults_only_run_when_missing(self):
        self.output("""
fallback() { print("fallback"); return 3 }
get(..kw opts) { return opts.value ?? fallback() }
print(get(value=1))
print(get())
""", "1\nfallback\n3\n")
        self.reject("get(..kw opts) { return opts.timeout }\nprint(get(timeot=5))", "no field 'timeout'")

    def test_fixed_generic_override_specializes_only_winning_value(self):
        self.output("""
generic T
show(T x) { print(x) }
a = (x=1,)
b = (x="hi",)
show(...a, x=false)
show(...a, ...b)
""", "false\nhi\n")

    def test_positional_keyword_and_keyword_only(self):
        self.output("""
show(...rest, bool flag=false, ..kw opts) { print(rest, flag, opts) }
a = (2, 3)
b = (width=5, height=9)
show(1, ...a, flag=true, ...b, width=10)
show(5)
""", "(1, 2, 3) true (width=10, height=9)\n(5,) false ()\n")

    def test_print_spreads(self):
        self.output("""
relay(...args, ..kw opts) { print(...args, ...opts) }
relay("hi", 2, sep="-")
relay()
print(...(1,2), ...(sep="-", end="!"), sep="+")
""", "hi-2\n\n1+2!")

    def test_floordiv_and_scalar_builtin_spreads(self):
        self.output("""
quotient(...args) { return floordiv(...args) }
pair = (10, 5)
uint64 n = 7
print(floordiv(...pair), quotient(-7, 3), floordiv(...(n,), 2), floordiv(29,...(n,)))
print(str(...(5,)), sum(...([1,2,3],)), copy(...([7],)))
""", "2 -3 3 4\n5 6 [7]\n")
        self.reject("print(floordiv(...[1,2]))", "only into a typed rest")
        self.reject("print(floordiv(...(1,2,3)))", "two positional arguments")
        self.reject("print(floordiv(...(x=1,y=2)))", "two positional arguments")

    def test_method_shapes(self):
        self.output("""
class C {
    int id
    show(...args, ..kw opts) { print(this.id, args, opts.value ?? 0) }
}
c = C(4)
c.show(1, 2, value=3)
c.show()
""", "4 (1, 2) 3\n4 () 0\n")

    def test_invalid_rest_declarations(self):
        for params, message in [
            ("int ...xs=[1]", "rest parameter cannot have a default"),
            ("...a, ...b", "only one positional rest"),
            ("int ...a, str ...b", "only one positional rest"),
            ("..kw opts, int x", "keyword rest must be the last"),
            ("int ..kw opts", "keyword rest cannot have a declared type"),
            ("copy int ...xs", "invalid rest parameter qualifier"),
            ("...args, ..kw args", "duplicate parameter"),
        ]:
            with self.subTest(params=params):
                self.reject(f"f({params}) {{}}", message)

    def test_invalid_arguments(self):
        for params, args, message in [
            ("int a, int b", "...[1,2]", "only into a typed rest"),
            ("int a, int ...xs", "...[1,2]", "only into a typed rest"),
            ("...args", "...[1,2]", "only into a typed rest"),
            ("...args", '...{"x":1}', "dictionary and set keys"),
            ("...args", "...1", "a spread requires"),
            ("...args", "...(x=1,y=2)", "unknown argument"),
            ("int ...xs", "xs=[1,2]", "unknown argument"),
            ("int ...xs", '"a"', "cannot convert str to int"),
            ("..kw opts", "x=2, x=7", "supplied twice"),
            ("int x", "x=2, ...(x=7,)", "supplied twice"),
            ("int ...xs, bool flag=true", "flag=false, ...(1,2)", "positional argument after named"),
        ]:
            with self.subTest(params=params, args=args):
                self.reject(f"f({params}) {{}}\nf({args})", message)


class StackArguments(CompilerCase):
    def test_native_scalar_rest_uses_caller_owned_pointer_count(self):
        self.output("""
noinline total(int ...xs) { return xs.sum() }
noinline real(double ...xs) { return xs.sum() }
noinline work(int n) heap(0,static) {
    return total(n,n+1,n+2,n+3,n+4) + total(n+5,n+6)
}
print(work(4), work(9), real(1.25,2.5,0.125))
""", "49 84 3.875\n")
        lower = self.command("lower").stdout
        self.assertIn(b"native pointer/count pack int arguments", lower)
        self.assertIn(b"native pointer/count pack double arguments", lower)
        self.assertIn(b"packed list arguments", lower)
        self.output("""
noinline mutate(int ...xs) { xs[0]=17; return xs }
xs=mutate(1,2,3)
print(xs)
""","[17, 2, 3]\n")
        self.assertNotIn(b"native pointer/count pack", self.command("lower").stdout)

    def test_all_primitive_representations(self):
        cases = [
            ("bool", "true, false, true"),
            ("int8", "3, -2, 7"),
            ("uint8", "0, 128, 255"),
            ("int16", "300, -257, 740"),
            ("uint16", "0, 32768, 65535"),
            ("int", "1, -2147483648, 2147483647"),
            ("uint32", "0, 2147483648, 4294967295"),
            ("int64", "7, -9223372036854775808, 9223372036854775807"),
            ("uint64", "0, 9223372036854775808, 18446744073709551615"),
            ("float", "1.25, 2.5, 0.125"),
            ("double", "1.25, 2.5, 0.125"),
        ]
        for ty, args in cases:
            with self.subTest(ty=ty):
                self.output(f"show({ty} ...xs) {{print(xs, xs.len())}}\nshow({args})\nshow()",
                            f"[{args}] 3\n[] 0\n")
                lower = self.command("lower").stdout
                self.assertIn(b"arguments on stack, at most 3 elements", lower)
                self.assertNotIn(b"rt_stack_args", lower)

    def test_scalar_no_heap_even_with_literal_spreads(self):
        self.output("""
sum(int ...xs) { return xs.sum() }
work() heap(0, static) {
    return sum(...(1, 2), 3, ...(4, 5), ...[6, 7]) + sum(...[]) + sum()
}
print(work())
""", "28\n")

    def test_generic_element_type_and_empty_bound(self):
        self.output("""
generic T
show(T a, T ...xs) { print(a, xs) }
show(3)
show(4, 5, 6)
show("first", "next")
""", "3 []\n4 [5, 6]\nfirst [next]\n")
        self.reject("generic T\nf(T ...xs) {print(xs)}\nf()", "cannot infer the element type")

    def test_generic_literals_defer_to_stronger_evidence(self):
        self.output("""
generic T
show(T ...xs) { print(xs) }
generic T
pair(T first, T ...xs) { print(first, xs) }
uint8 n = 3
show(1, n, 2)
show(1, 2.5)
show(2.5, 1)
show([], [1,2])
pair(1, 2.5)
pair(n, ...[])
""", "[1, 3, 2]\n[1.0, 2.5]\n[2.5, 1.0]\n[[], [1, 2]]\n1.0 [2.5]\n3 []\n")
        self.reject("generic T\nshow(T ...xs) {print(xs)}\nuint8 n=5\nshow(1000,n)", "literal does not fit uint8")

    def test_generic_list_literal_spread_has_no_heap_cost(self):
        self.output("""
generic T
show(T ...xs) { print(xs) }
work() heap(0, static) { show(...[1, 2]); show(3, ...[4, 5]); show(...[], 7) }
work()
""", "[1, 2]\n[3, 4, 5]\n[7]\n")

    def test_single_spread_borrows_strided_view(self):
        self.output("""
pack(int ...xs) { return xs.sum() }
work(list(int) ys) heap(0) { return pack(...ys[:]) }
print(work([1, 2, 3]))
""", "6\n")
        self.assertNotIn(b"arguments on stack", self.command("lower").stdout)

    def test_single_spread_mutation_and_escape_are_isolated(self):
        self.output("""
show(int ...xs) { xs[0] = 99; print(xs) }
forward(int ...xs) { return xs }
ys = [1, 2, 3]
show(...ys)
zs = forward(...ys)
zs[0] = 5
print(ys, zs)
""", "[99, 2, 3]\n[1, 2, 3] [5, 2, 3]\n")

    def test_mixed_spread_range_proofs(self):
        self.output("""
sum(int ...xs) { return xs.sum() }
sample(list(int) ys) heap(0) {
    return sum(3, ...ys[:3], 4, ...ys[-2:], ...ys[:-3], ...ys[3:])
}
print(sample([1, 2, 3, 4]))
""", '25\n')
        lower=self.command("lower").stdout
        self.assertIn(b"native pointer/count pack int",lower)
        self.assertIn(b"call sample, typed argument frame ABI, packed list arguments",lower)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_borrowed_contiguous32>",listing)
        self.assertNotIn(b"<rt_view>",listing)
        self.assertNotIn(b"<rt_view_words>",listing)
        self.assertNotIn(b"<rt_stack_args>",listing)

    def test_native_mixed_scalar_spans_pack_in_order_for_each_width(self):
        for ty, val, first, last, expected in (
            ("bool", "true,false,true", "false", "true", "[false, true, false, true, true, true]"),
            ("int8", "3,-2,7", "9", "-4", "[9, 3, -2, 7, 7, -4]"),
            ("int16", "300,-257,740", "900", "-400", "[900, 300, -257, 740, 740, -400]"),
            ("int", "3000,-2570,7400", "9000", "-4000", "[9000, 3000, -2570, 7400, 7400, -4000]"),
            ("int64", "3000000000,-2570000000,7400000000", "9000000000", "-4000000000",
             "[9000000000, 3000000000, -2570000000, 7400000000, 7400000000, -4000000000]"),
            ("float", "1.25,-2.5,0.125", "9.5", "-4.25", "[9.5, 1.25, -2.5, 0.125, 0.125, -4.25]"),
            ("double", "1.25,-2.5,0.125", "9.5", "-4.25", "[9.5, 1.25, -2.5, 0.125, 0.125, -4.25]"),
        ):
            with self.subTest(ty=ty):
                self.output(f"""
noinline show({ty} ...xs) {{ print(xs) }}
measure(list({ty}) values, {ty} first, {ty} last) {{
    show(first, ...values[:3], ...values[-1:], ...values[:0], last)
}}
list({ty}) values=[{val}]
measure(values,{first},{last})
""",expected+"\n")
                lower=self.command("lower").stdout
                self.assertIn(b"native pointer/count pack",lower)
                self.assertIn(b"call measure, typed argument frame ABI, packed list arguments",lower)
                self.assertEqual(lower.count(b"16-byte borrowed subview"),3)

    def test_unbounded_or_oversized_mixed_spread(self):
        prefix = "count(int ...xs) {return xs.len()}\n"
        self.reject(prefix + "measure(list(int) xs) {return count(1, ...xs)}", "build a list first")
        self.reject(prefix + "measure(list(int) xs) {return count(1, ...xs[:500000])}", "stack limit")
        self.reject(prefix + "xs = [1, 2]\nfor i in 1..12 { print(count(i,...xs)); xs.append(i) }",
                    "mixed spread length is unbounded")

    def test_managed_elements_and_lists(self):
        self.output("""
show(str ...xs) { print(xs, xs.len()) }
rows(list(int) ...xs) { print(xs, xs.len()) }
labels = ["a", "b"]
show("first", ...labels, "last", ...labels[:])
rows([1, 2], [3, 4])
""", '[first, a, b, last, a, b] 6\n[[1, 2], [3, 4]] 2\n')

    def test_managed_alias_outlives_call(self):
        self.output("""
keep(str ...xs) { return xs }
exercise() heap(2048) {
    for i in 1..1000 {
        a = keep("test" + str(i), "b" + str(i))
        b = keep("other", "row")
        assert a[0] == "test" + str(i) && a[1] == "b" + str(i)
        assert b[0] == "other"
    }
}
exercise()
""", "")

    def test_escape_requires_storage_even_through_aliases(self):
        prefix = """
id(list(int) values) { return values }
nested(list(int) ...rows) { return rows[0] }
first(...args) { return args.0 }
"""
        for result in ["xs", "xs[:]", "(name=\"row\", data=xs)", "id(xs)", "nested(xs)", "first(xs, 42)"]:
            with self.subTest(result=result):
                self.fails(prefix + f"""
get(int ...xs) {{ return {result} }}
noinline relay() {{ return get(1, 2, 3) }}
exercise() heap(0) {{ print(relay()) }}
exercise()
""", "OutOfMemory", "err")

    def test_read_only_forwarding_uses_no_heap(self):
        self.output("""
count(list(int) values) { return values.len() }
size(int ...xs) { return count(xs) }
exercise() heap(0) { print(size(1, 2, 3)) }
exercise()
""", "3\n")

    def test_escape_changed_with_identical_signature(self):
        source = """
list(int) keep(list(int) old, int ...xs) { return old }
use(list(int) old) heap(0) { return keep(old, 1, 2, 3) }
print(use([8]))
"""
        self.output(source, "[8]\n")
        self.output(source, "[8]\n")
        self.fails(source.replace("return old", "return xs"), "OutOfMemory", "err")
        self.output(source, "[8]\n")

    def test_inlining_unrolling_and_register_pins(self):
        self.output("""
inline pack(int ...xs) { return xs.sum() }
inline work(int a) { return pack(1, a, 3) }
check(int a) {
    saved1 int x = a
    saved2 int y = a + 1
    z = pack(x, y, a)
    release x
    release y
    unroll(4) for i in 1..12 { z += work(i) }
    return z
}
print(check(5))
""", "142\n")

    def test_stack_limit_and_pack_limit(self):
        self.fails("pack(int ...xs){return xs.sum()}\nwork() stack(256) {return pack(1,2,3)}\nprint(work())",
                   "StackOverflow")
        args = ",".join(map(str, range(64)))
        self.output(f"pack(int ...xs) {{return xs.sum()}}\nprint(pack({args}))", "2016\n")
        self.reject(f"pack(...xs) {{return xs.len()}}\nprint(pack(...({args}), 3))",
                    "too many arguments after spreading")


class StackedRecords(CompilerCase):
    layouts = ("aos", "soa", "aosoa(8)", "aosoa(simd)", "aosoa(line)")

    def test_layout_and_strided_mixed_spread(self):
        source = """
LAYOUT dataclass R { int x; str name; list(int) values }
show(R ...rows) {
    print(rows.len(), rows[0].name, rows[-1].x)
    for item in rows[:][1:] { print(item.x, item.values[0]) }
}
work(list(R) table) heap(0) {
    show(table[0], ...table[:2], table[-1], ...table[:3], table[1])
}
soa table = [R(k, "n" + str(k), [k + 10]) for k in 1..8]
work(table)
"""
        for layout in self.layouts:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), "8 n1 2\n1 11\n2 12\n8 18\n1 11\n2 12\n3 13\n2 12\n")
                self.assertIn(b"rt_stack_rows pack R arguments on stack", self.command("lower").stdout)

    def test_snapshot_and_copy_on_write(self):
        source = """
LAYOUT dataclass R { int x; str name; list(int) values }
show(R ...rows) {
    saved = rows[:]
    rows[0].values[0] = 101
    rows[-1].name = "new"
    print(rows[0].values, rows[-1].name, saved[-1].values, saved[0].name)
}
aosoa(4) table = [R(k, "n" + str(k), [k + 10]) for k in 1..8]
show(table[0], ...table[:3], table[1])
print(table[0].values, table[1].name)
"""
        for layout in self.layouts:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), '[101] new [12] n1\n[11] n2\n')

    def test_escape_through_returned_view_and_helper(self):
        source = """
LAYOUT dataclass R { int x; str name; list(int) values }
take(list(R) items) { return items }
reverse(R ...rows) { return take(rows[:]) }
make(int n) {
    a = R(n, "first" + str(n), [n])
    b = R(n, "last" + str(n), [n + 1])
    return reverse(a, b)
}
for i in 1..100 {
    a = make(i)
    b = make(i + 1)
    assert a[0].values[0] == i && a[1].name == "last" + str(i)
    assert b[0].values[0] == i + 1 && b[1].name == "last" + str(i + 1)
}
"""
        for layout in self.layouts:
            with self.subTest(layout=layout):
                self.output(source.replace("LAYOUT", layout), "")

    def test_tuple_and_generic_records(self):
        self.output("""
f((int, str) ...xs) { print(xs) }
generic T
show(T ...xs) { print(xs) }
struct R { int x }
f(...[(1,"a"), (2,"b")])
show(R(2), R(5))
""", "[(1, a), (2, b)]\n[R(x=2), R(x=5)]\n")

    def test_exact_row_type(self):
        source = """
dataclass A { int x }
dataclass B extends A { int y }
show(A ...xs) { print(xs) }
"""
        for arg in ("B(1, 2)", "...(B(1, 2),)", "...[B(1, 2)]"):
            with self.subTest(arg=arg):
                self.reject(source + f"show({arg})", "collection element must be exactly A")


class WorkerArguments(CompilerCase):
    def test_bounded_mixed_spread_with_handle_transfers(self):
        self.output("""
worker(int ...xs) { return xs.sum() }
run_one(list(int) ys) {
    for i in 0..25 {
        t=thread.start(worker, i, ...ys[:2], i + 1)
        moved=t
        value=join(moved)
        assert value == i + i + 8
    }
}
run_one([3,4,5])
""", "")

    def test_direct_worker_mixed_spreads(self):
        self.output("""
worker(int ...xs){return xs.sum()}
x=[1,2]
t=thread.start(worker,3,...x[:])
print(join(t))
""", "6\n")
        self.output("""
dataclass R { int value; str name }
worker(R ...xs) { return xs[:] }
soa ys = [R(1,"one"), R(2,"two"), R(3,"three")]
t = thread.start(worker, R(4,"four"), ...ys[:], R(5,"five"))
print(join(t))
""", '[R(value=4, name=four), R(value=1, name=one), R(value=2, name=two), R(value=3, name=three), R(value=5, name=five)]\n')

    def test_unknown_worker_lengths_and_growth_are_rejected(self):
        self.reject("""
worker(int ...xs){ return xs.sum() }
run_one(list(int) items) {
    h = thread.start(worker, 1, ...items)
    return join(h)
}
print(run_one([1,2]))
""", "mixed spread length is unbounded")
        self.reject("""
worker(int ...xs) { return xs.sum() }
x=[1,2]
for i in 0..3 { t=thread.start(worker, 3, ...x); print(join(t)); x.append(i) }
""", "mixed spread length is unbounded")

    def test_join_bounds_and_worker_outcomes_stay_checked(self):
        self.fails("""
worker(int ...xs){ return xs }
run_one(list(int) ys, int n) {
    t=thread.start(worker,3,...ys[:3], 7)
    moved=t
    return join(moved)[n]
}
print(run_one([5],3))
""", "OutOfBounds")
        self.fails("""
worker(int ...xs) { return xs[4] }
x=[1,2]
t=thread.start(worker,3,...x[:])
print(join(t))
""", "Panicked", "err")

    def test_direct_typed_worker(self):
        self.output("""
worker(int ...inputs) { return inputs.sum() }
h = thread.start(worker, 1,2,3)
print(join(h))
""", "6\n")

    def test_borrowed_slice_through_multiple_frames(self):
        self.output("""
worker(list(int) items) { return items }
start(list(int) rows) { return thread.start(worker, rows[:]) }
helper(list(int) rows) { return start(rows[1:]) }
fork_worker(int ...inputs) { return helper(inputs) }
run_one(int i) { return fork_worker(i, i+1, i+2, i+3, i+4) }
for i in 1..25 {
    a = run_one(i)
    b = run_one(i + 10)
    y = join(b)
    x = join(a)
    assert y == [i+11, i+12, i+13, i+14]
    assert x == [i+1, i+2, i+3, i+4]
}
""", "")

    def test_worker_spread_after_reversed_row_views(self):
        self.output("""
soa dataclass R { int x; str name; list(int) data }
worker(R ...inputs) { return inputs[:] }
send(list(R) xs) { return thread.start(worker, ...xs[1:]) }
start(R ...inputs) { return send(inputs[:]) }
fork_worker(int n) {
    return start(R(n,"first"+str(n),[n]), R(n+1, "last"+str(n), [n+1]))
}
for i in 1..25 {
    a = fork_worker(i)
    b = fork_worker(i+1)
    x = join(a)
    y = join(b)
    assert x[0].name == "last" + str(i) && x[0].data[0] == i + 1
    assert y[0].name == "last" + str(i+1) && y[0].data[0] == i + 2
}
""", "")

    def test_direct_record_worker(self):
        self.output("""
aosoa(4) dataclass R { str x; list(int) n }
worker(R ...rows) { return rows[0].n[0], rows[-1].x }
a = thread.start(worker, R("ok", [7]), R("end", [9]))
print(join(a))
""", "(7, end)\n")


    def test_rest_result_uses_caller_stack_until_final_read(self):
        for target in ("v1","v3"):
            self.source("""
noinline get(int ...xs) { return xs[:] }
noinline trim(int ...xs) { return xs[1:] }
noinline work(int n) heap(0, static) {
    total=0
    for i in 1..n { total+=trim(i,i+1,i+2).sum() }
    return total
}
noinline exercise() heap(0, static) { print(get(1,2,3),work(10)) }
exercise()
""")
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"[1, 2, 3] 140\n")
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"native caller-borrowed list result"),2)
            self.assertEqual(report.count(b"native pointer/count pack"),2)
            self.assertEqual(report.count(b"shared borrowed span home, no pointer/count copy"),2)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_stack_args>",b"<rt_view_words>",b"<rt_clone>",b"<rt_copy_packed>",b"<rt_result>",b"<rt_enter>"):
                self.assertNotIn(helper,listing)

    def test_rest_borrow_result_cache_rejects_actual_frame_escape(self):
        source="""
noinline get(int ...xs) { return xs[1:] }
noinline relay() { print(get(1,2,3)) }
relay()
"""
        escape=source.replace("print(get(1,2,3))","return get(1,2,3)").replace("relay()\n","print(relay())\n")
        for text in (source,escape,source):
            self.source(text)
            self.assertEqual(self.command("run").stdout,b"[2, 3]\n")
            report=self.command("lower").stdout
            self.assertEqual(report,self.command("lower","--no-cache").stdout)
            self.assertEqual(report.count(b"native caller-borrowed list result"),1 if text==source else 0)
            self.assertEqual(report.count(b"register span result"),1 if text==source else 0)

    def test_rest_borrow_result_survives_callee_scalar_read_loop_expansion(self):
        self.source("""
noinline trim(int ...xs) {
    total=0
    unroll(2) for x in xs { total+=x }
    if total>0 { return xs[1:] }
    return xs[:1]
}
print(trim(1,2,3),trim(-1,-2,-3))
""")
        self.assertEqual(self.command("run").stdout,b"[2, 3] [-1]\n")
        report=self.command("lower").stdout
        self.assertIn(b"unroll(2)",report)
        self.assertEqual(report.count(b"native caller-borrowed list result"),2)

    def test_native_rest_borrow_accepts_scalar_prefix_and_empty_packet(self):
        self.source("""
noinline window(int lo,int hi,int ...xs) { return xs[lo:hi] }
noinline exercise() heap(0, static) {
    print(window(1,3,10,20,30,40),window(0,9,4,5,6),window(0,5))
}
exercise()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"[20, 30] [4, 5, 6] []\n")
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"native caller-borrowed list result"),3)
            self.assertIn(b"native pointer/count pack int arguments on stack, at most 0 elements",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_stack_args>",b"<rt_view_words>",b"<rt_clone>",b"<rt_result>",b"<rt_enter>"):
                self.assertNotIn(helper,listing)

    def test_native_rest_borrow_keeps_computed_negative_bound_panic(self):
        self.source("""
noinline window(int lo,int hi,int ...xs) { return xs[lo:hi] }
noinline work(int lo) heap(0, static) { return window(lo,2,3,4,5).len() }
print(work(1))
match work(-1) { ok(v)=>print(v) panic(e)=>print(e) }
""")
        self.assertEqual(self.command("run").stdout,b"1\nOutOfBounds\n")
        self.assertIn(b"native caller-borrowed list result",self.command("lower").stdout)

    def test_rest_packet_generation_cannot_overwrite_live_old_result(self):
        self.source("""
noinline get(int ...xs) { return xs[:] }
noinline work() {
    list(int) old=[]
    for i in 1..3 {
        a=get(i,i+1)
        if i==1 { old=a }
        print(old,a)
    }
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"[1, 2] [1, 2]\n[1, 2] [2, 3]\n[1, 2] [3, 4]\n")
        self.assertNotIn(b"native caller-borrowed list result",self.command("lower").stdout)

    def test_mixed_rest_result_copies_native_local_owner_and_borrowed_subrange(self):
        for source,plan in (
            ("""
noinline trim(int ...xs) { return xs[1:] }
a=[10,20,30]
print(trim(5,...a,40),a)
""",""),
            ("""
noinline trim(int ...xs) { return xs[1:] }
a=[10,20,30]
print(trim(5,...a[:3],40),a)
""","16-byte statically selected borrowed scalar snapshot"),
        ):
            for target in ("v1","v3"):
                self.source(source)
                flags=("--target="+target,)
                self.assertEqual(self.command("run",*flags).stdout,b"[10, 20, 30, 40] [10, 20, 30]\n")
                report=self.command("lower",*flags).stdout
                self.assertIn(b"native pointer/count pack",report)
                self.assertIn(b"native caller-borrowed list result",report)
                if plan: self.assertIn(plan.encode(),report)
                listing=self.command("build","--asm","--no-cache",*flags).stdout
                for helper in (b"<rt_stack_args>",b"<rt_view_words>",b"<rt_clone>",b"<rt_copy_packed>",
                               b"<rt_new_packed>",b"<rt_push_packed>",b"<rt_drop_packed>",b"<rt_enter>",b"<rt_result>"):
                    self.assertNotIn(helper,listing)

    def test_mixed_rest_result_is_independent_of_later_spread_source_mutation(self):
        self.source("""
noinline trim(int ...xs) { return xs[1:] }
a=[10,20,30,40]
b=trim(5,...a[1:3],50)
a[1]=99
print(a,b)
""")
        self.assertEqual(self.command("run").stdout,b"[10, 99, 30, 40] [20, 30, 50]\n")
        report=self.command("lower").stdout
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        self.assertIn(b"native caller-borrowed list result",report)

    def test_mixed_rest_result_keeps_old_slice_when_source_changed_before_pack(self):
        source="""
noinline trim(int ...xs) { return xs[1:] }
noinline work() heap(48, static) {
    a=[10,20,30,40]
    v=a[1:3]
    a[1]=99
    b=trim(5,...v,50)
    return a[1]+b.sum()
}
print(work())
"""
        self.output(source,"199\n")
        report=self.command("lower").stdout
        self.assertIn(b"16-byte statically selected independent scalar snapshot",report)
        self.assertIn(b"native caller-borrowed list result",report)
        self.assertIn(b"heap: at most 48 bytes",self.command("bounds").stdout)
        self.reject(source.replace("heap(48, static)","heap(47, static)"),
                    "heap bound of 48 bytes in 'work' exceeds heap(47, static)")

    def test_mixed_rest_snapshot_moves_dead_source_without_extra_heap(self):
        source="""
noinline trim(int ...xs) { return xs[1:] }
noinline work() heap(32, static) {
    a=[10,20,30,40]
    b=trim(5,...a[1:3],50)
    return b.sum()
}
print(work())
"""
        self.output(source,"100\n")
        report=self.command("lower").stdout
        self.assertIn(b"move dead scalar owner into independent range, no allocation",report)
        self.assertIn(b"native caller-borrowed list result",report)
        self.assertIn(b"heap: at most 32 bytes",self.command("bounds").stdout)
        self.reject(source.replace("heap(32, static)","heap(31, static)"),
                    "heap bound of 32 bytes in 'work' exceeds heap(31, static)")

    def test_fixed_array_rest_spread_and_returned_span_use_zero_heap_in_loop(self):
        source="""
noinline trim(int ...xs) { return xs[1:] }
noinline work(int n) heap(0, static) {
    total=0
    for i in 1..n {
        int a[3]=[i,i+1,i+2]
        total+=trim(0,...a,i+3).sum()
    }
    return total
}
print(work(10))
"""
        for target in ("v1","v3"):
            self.source(source)
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"280\n")
            report=self.command("lower",*flags).stdout
            self.assertIn(b"inline stack storage, packed stores, descriptor-free frame",report)
            self.assertIn(b"native pointer/count pack",report)
            self.assertIn(b"native caller-borrowed list result",report)
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_stack_args>",b"<rt_clone>",b"<rt_view_words>",b"<rt_copy_packed>",b"<rt_enter>",b"<rt_result>"):
                self.assertNotIn(helper,listing)

    def test_fixed_array_subrange_spread_is_copied_to_stack_before_source_edit(self):
        self.source("""
noinline trim(int ...xs) { return xs[1:] }
noinline work() heap(0, static) {
    int a[4]=[10,20,30,40]
    b=trim(5,...a[1:3],50)
    a[1]=99
    print(a,b)
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"[10, 99, 30, 40] [20, 30, 50]\n")
        report=self.command("lower").stdout
        self.assertIn(b"16-byte statically selected borrowed scalar snapshot",report)
        self.assertIn(b"native caller-borrowed list result",report)
        self.assertIn(b"static heap ceiling: 0 bytes",self.command("bounds").stdout)

    def test_fixed_rest_spread_aliases_end_before_later_mutation(self):
        self.source("""
noinline trim(int ...xs) { return xs[1:] }
noinline work() heap(0, static) {
    int a[3]=[10,20,30]
    b=trim(5,...a,40)
    c=trim(0,...a[:2],50)
    a[0]=99
    print(a,b,c)
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"[99, 20, 30] [10, 20, 30, 40] [10, 20, 50]\n")
        report=self.command("lower").stdout
        self.assertIn(b"direct fixed-array store, no copy on write",report)
        self.assertEqual(report.count(b"native caller-borrowed list result"),2)
        self.assertIn(b"static heap ceiling: 0 bytes",self.command("bounds").stdout)

    def test_mixed_rest_loop_preserves_previous_result_of_same_pack_site(self):
        self.source("""
noinline trim(int ...xs) { return xs[1:] }
noinline work() {
    list(int) old=[]
    for i in 1..3 {
        int a[2]=[i,i+10]
        b=trim(0,...a,i+20)
        if i==1 { old=b }
        print(old,b)
    }
}
work()
""")
        self.assertEqual(self.command("run").stdout,b"[1, 11, 21] [1, 11, 21]\n[1, 11, 21] [2, 12, 22]\n[1, 11, 21] [3, 13, 23]\n")
        self.assertNotIn(b"native caller-borrowed list result",self.command("lower").stdout)

    def test_borrowed_rest_register_result_empty_discard_and_larger_argument_packet(self):
        self.source("""
noinline trim(int ...xs) { return xs[1:] }
noinline window(int lo,int hi,int ...xs) { return xs[lo:hi] }
noinline work() heap(0, static) {
    a=trim(1,2,3)
    b=trim()
    c=window(1,3,10,20,30,40)
    print(a,b,c)
    _ = trim(7,8,9)
}
work()
""")
        for target in ("v1","v3"):
            flags=("--target="+target,)
            self.assertEqual(self.command("run",*flags).stdout,b"[2, 3] [] [20, 30]\n")
            report=self.command("lower",*flags).stdout
            self.assertEqual(report.count(b"register span result"),4)
            self.assertEqual(report.count(b"register span result, 2-word register arguments"),3)
            self.assertEqual(report,self.command("lower","--no-cache",*flags).stdout)

    def test_exact_returned_rest_extent_sum_keeps_checked_overflow_and_empty_identity(self):
        source="""
noinline trim(int8 ...xs) { return xs[1:] }
noinline sample(int8 v) { return trim(0,v,1).sum() }
noinline empty(int ...xs) { return xs[99:] }
noinline empty_sum() { return empty(1,2,3).sum() }
print(sample(20),empty_sum())
match sample(127) { ok(v)=>print(v) panic(e)=>print(e) }
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"21 0\nIntegerOverflow\n")
        report=self.command("lower").stdout
        self.assertIn(b"inline proven extent (2 elements)",report)
        self.assertIn(b"inline proven extent (0 elements)",report)
        dynamic=source.replace("trim(0,v,1)","trim(0,v,1,2)")
        self.source(dynamic)
        self.assertEqual(self.command("run").stdout,b"23 0\nIntegerOverflow\n")
        report=self.command("lower").stdout
        self.assertIn(b"inline proven extent (3 elements)",report)
        self.assertEqual(report,self.command("lower","--no-cache").stdout)
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"21 0\nIntegerOverflow\n")
        self.assertIn(b"inline proven extent (2 elements)",self.command("lower").stdout)

    def test_accounted_borrowed_span_call_restores_dynamic_stack_and_failure_state(self):
        import re
        source="""
noinline trim(int ...xs) { return xs[1:] }
noinline sample(int n) { return trim(0,n,1).sum() }
noinline relay(int n) { return sample(n)+1 }
outer(int n) stack(LIMIT) { return relay(n) }
match outer(2) { ok(v)=>print(v) panic(e)=>print(e) }
match relay(2147483647) { ok(v)=>print(v) panic(e)=>print(e) }
print(relay(3))
"""
        self.source(source.replace("LIMIT","4096"))
        report=self.command("stack").stdout.decode()
        sizes={name:int(n) for name,n in re.findall(r"(?m)^(\w+): frame (\d+) bytes",report)}
        self.assertEqual(report.count("directly accounted native frame"),2)
        boundary=sum(sizes[name] for name in ("trim","sample","relay","outer"))
        for delta in (0,-1,1):
            self.source(source.replace("LIMIT",str(boundary+delta)))
            expected=(b"4\n" if delta>=0 else b"StackOverflow\n")+b"IntegerOverflow\n5\n"
            self.assertEqual(self.command("run").stdout,expected)
            self.assertEqual(self.command("run","--no-cache").stdout,expected)
        listing=self.command("build","--asm","--no-cache").stdout
        body=re.split(rb"(?m)^\w+:\n",listing.split(b"sample:\n",1)[1],maxsplit=1)[0]
        self.assertNotIn(b"<rt_reserve_default>",body)
        self.assertNotIn(b"<rt_leave_plain>",body)
        self.assertIn(b"<rt_stack_probe>",body)
