import copy
import random

from support import CompilerCase


class NestedListTests(CompilerCase):
    def test_literals_and_typed_empty_rows(self):
        self.output("""xs = [[], [1], [], [2, 3]]
list(list(int)) ys = [[], [], []]
ys[0].append(7)
ys[1] = [5,6]
ys[-1].extend(xs[-1])
print(xs, ys, ys[1].sum(), ys[-1][-1])
""", "[[], [1], [], [2, 3]] [[7], [5, 6], [2, 3]] 11 3\n")
        self.reject("print([[], []])", "empty list needs an element type")

    def test_mutations_preserve_shared_values(self):
        self.output("""xs = [[1,2],[3,4]]
ys = copy(xs)
xs[1][0] += 44
xs[-1].append(55)
xs[0].insert(1, 3)
print(ys, xs)
print(xs[1].pop(-2), xs[0].remove(1), xs)
xs[1].extend(xs[0])
xs[1].sort()
xs[0].clear()
xs[0].append(19)
print(xs)
""", "[[1, 2], [3, 4]] [[1, 3, 2], [47, 4, 55]]\n4 3 [[1, 2], [47, 55]]\n[[19], [1, 2, 47, 55]]\n")
        self.output("""a = [[[1,2],[3,4]],[[5],[6,7]]]
b = copy(a)
a[-1][-1][-1] *= 2
a[0][-2].append(77)
a[-1].append([1,2])
a[0].reverse()
print(a, b)
""", "[[[3, 4], [1, 2, 77]], [[5], [6, 14], [1, 2]]] [[[1, 2], [3, 4]], [[5], [6, 7]]]\n")

    def test_mutating_void_value_parameter_requires_explicit_copy_of_live_owner(self):
        mutate="""noinline mutate(list(int) values) {
    values.append(9)
    print(values)
}
"""
        self.reject(mutate+"xs=[1,2]\nmutate(xs)\nprint(xs)\n","requires copy(argument)")
        self.reject(mutate+"xs=[1,2]\nys=xs\nmutate(ys)\nprint(xs)\n","requires copy(argument)")
        self.reject(mutate+"xs=[1,2]\nys=xs\nmutate(xs)\nprint(ys)\n","requires copy(argument)")
        self.reject(mutate+"""
noinline run(bool flag) {
    xs=[1,2]
    ys=xs
    if flag { print(0) }
    mutate(xs)
    print(ys)
}
run(true)
""","requires copy(argument)")
        self.reject(mutate+"""
noinline relay(list(int) values) { mutate(values) }
xs=[1,2]
relay(xs)
print(xs)
""","requires copy(argument)")
        self.output(mutate+"xs=[1,2]\nmutate(copy(xs))\nprint(xs)\n","[1, 2, 9]\n[1, 2]\n")
        self.output(mutate.replace("list(int)","copy list(int)")+
                    "xs=[1,2]\nmutate(xs)\nprint(xs)\n","[1, 2, 9]\n[1, 2]\n")
        self.output(mutate+"xs=[1,2]\nmutate(xs)\n","[1, 2, 9]\n")
        self.output("""
noinline mutate(list(int) values) {
    values=copy(values)
    values.append(9)
    print(values)
}
xs=[1,2]
mutate(xs)
print(xs)
""","[1, 2, 9]\n[1, 2]\n")
        self.output("""
noinline mutate(list(int) values) {
    values=[3]
    values.append(9)
    print(values)
}
xs=[1,2]
mutate(xs)
print(xs)
""","[3, 9]\n[1, 2]\n")

    def test_mutating_scalar_value_parameter_requires_explicit_copy_of_live_owner(self):
        source="""noinline int err(OutOfMemory) mutate(list(int) values) {
    values.append(9)
    return values.len()
}
noinline int err(OutOfMemory) relay(list(int) values) { return mutate(values) }
"""
        for function in ("mutate", "relay"):
            self.reject(source+f"xs=[1,2]\nprint({function}(xs),xs)\n",
                        "requires copy(argument)")
            self.output(source+f"xs=[1,2]\nprint({function}(copy(xs)),xs)\n",
                        "3 [1, 2]\n")
            self.output(source+f"xs=[1,2]\nprint({function}(xs))\n","3\n")
        self.output(source.replace("mutate(list(int)", "mutate(copy list(int)")+
                    "xs=[1,2]\nprint(mutate(xs),xs)\n","3 [1, 2]\n")
        self.output("""noinline int read(list(int) values) { return values.len() }
xs=[1,2]
print(read(xs),xs)
""", "2 [1, 2]\n")

    def test_mutating_scalar_result_does_not_hide_typed_failure_loan(self):
        source="""
dataclass Rejected { int code }
noinline int err(Rejected | OutOfMemory) edit(list(int) values, int fail) {
    values.append(9)
    if fail != 0 { return err(Rejected(7)) }
    return values.len()
}
noinline int err(Rejected | OutOfMemory) relay(list(int) values, int fail) {
    return edit(values,fail)
}
run(int fail) {
    values=[1,2]
    match relay(values,fail) {
        err(Rejected e) => print(e.code,values)
        err(OutOfMemory e) => print(e)
        ok(n) => print(n)
    }
}
run(1)
run(0)
"""
        self.reject(source,"requires copy(argument)")
        self.output(source.replace("relay(values,fail)", "relay(copy(values),fail)"),
                    "7 [1, 2]\n3\n")

    def test_mutating_plain_product_result_requires_explicit_copy_of_live_owner(self):
        source="""
dataclass Pair { int count; int first }
noinline tuple_edit(list(int) values) {
    values.append(9)
    return values.len(), values[0]
}
noinline record_edit(list(int) values) {
    values.append(9)
    return Pair(values.len(),values[0])
}
noinline relay(list(int) values) { return record_edit(values) }
"""
        for function, read, output in (("tuple_edit","print(r.0,r.1,values)","3 1 [1, 2]\n"),
                ("record_edit","print(r.count,r.first,values)","3 1 [1, 2]\n"),
                ("relay","print(r.count,r.first,values)","3 1 [1, 2]\n")):
            self.reject(source+f"values=[1,2]\nr={function}(values)\n{read}\n",
                        "requires copy(argument)")
            self.output(source+f"values=[1,2]\nr={function}(copy(values))\n{read}\n",output)
        self.output("""
noinline edit(list(int) values) { values.append(9); return values }
values=[1,2]
other=edit(values)
print(values,other)
""", "[1, 2] [1, 2, 9]\n")

    def test_mutating_void_forwarder_preserves_field_on_typed_error(self):
        source="""
dataclass Rejected { int code }
struct Box { list(int) data; int tag }
noinline void err(Rejected | OutOfMemory) mutate(list(int) values,int fail) {
    values.append(99)
    if fail != 0 { return err(Rejected(7)) }
}
noinline void err(Rejected | OutOfMemory) relay(list(int) values,int fail) {
    mutate(values,fail)
}
run(int fail) {
    b=Box([1,2,3],42)
    match relay(b.data,fail) {
        err(Rejected e) => print(e.code,b.data,b.tag)
        err(OutOfMemory e) => print(e,b.data,b.tag)
        ok(_) => print("ok")
    }
}
run(1)
"""
        self.reject(source,"requires copy(argument)")
        self.source(source.replace("relay(b.data,fail)","relay(copy(b.data),fail)"))
        for flags in (("--no-cache",),()):
            self.assertEqual(self.command("run",*flags).stdout,b"7 [1, 2, 3] 42\n")

    def test_owning_record_fields_require_copy_if_original_is_live(self):
        source="""
struct Box { list(int) data }
noinline run(bool flag) {
    xs=[1,2]
    b=Box(xs)
    if flag { print(0) }
    b.data.append(3)
    print(xs,b.data)
}
run(true)
"""
        self.reject(source,"cannot mutate a dynamic collection")
        self.output(source.replace("Box(xs)","Box(copy(xs))"),"0\n[1, 2] [1, 2, 3]\n")
        self.output(source.replace("print(xs,b.data)","print(b.data)"),"0\n[1, 2, 3]\n")

    def test_generic_bindings_and_nested_comprehensions(self):
        self.output("""generic T
T panic first(list(list(T)) rows) { return rows[0][0] }
generic T
list(T) err pair(T x) { return [x, x] }
matrix = [[i * j for i in 1..4] for j in 1..3]
p = pair(matrix)
p[0][0][0] = -1
print(first(matrix), first([["a"]]), first(p[1]), first(p[0]))
print([r.sum() for r in matrix])
""", "1 a 1 -1\n[10, 20, 30]\n")

    def test_search_equality_and_ordering(self):
        self.output("""a = [[1, 2], [3], [1, 2]]
b = copy(a)
b[0][0] = 8
print(a == b, a != b, a.count([1, 2]), a.index([3]) ?? -1)
print([1, 2] in a, [8] not in b, [8, 2] in b, a.index([99]) ?? -1)
print(a == a[:], a[-1] == a[0])
""", "false true 2 1\ntrue true true -1\ntrue true\n")
        self.reject("a = [[1], [2]]\na.sort()", "ordering is not defined")
        self.reject("print([[1], [2]].sorted())", "ordering is not defined")
        self.reject("print([[1], [2]].sum())", "cannot compute sum")

    def test_strings_and_utf16_round_trip(self):
        for kind in ["str", "utf8", "utf16"]:
            with self.subTest(kind=kind):
                self.output(f"""list(list({kind})) rows = [["🍀", "漢字"], ["α", "β"]]
b = copy(rows)
rows[0][1] = "🌍"
rows[-1].reverse()
print(rows, f"before={{b}}", rows[0].join("-"))
print(rows.count(b[0]), rows.index(b[0]) ?? -1)
""", "[[🍀, 🌍], [β, α]] before=[[🍀, 漢字], [α, β]] 🍀-🌍\n0 -1\n")

    def test_nested_iteration_borrows_each_element(self):
        self.output("""a = [[1,2], [3,4]]
b = copy(a)
for row in a { for cell in row {
    cell += 5
    print(cell)
} }
print(a, b)
""", "6\n7\n8\n9\n[[6, 7], [8, 9]] [[1, 2], [3, 4]]\n")
        self.output("""a = [[[1,2],[3]],[[4],[5]]]
for plane in a {
    for row in plane {
        for cell in row {
            cell *= 2
        }
        row.append(41)
    }
}
print(a)
""", "[[[2, 4, 41], [6, 41]], [[8, 41], [10, 41]]]\n")
        self.output("""a = [[1], [], [3]]
for row in a { row.append(7) }
for cell in a[-1] { cell += 10 }
print(a)
""", "[[1, 7], [7], [13, 17]]\n")
        self.output("""a = [[1,2], [3,4]]
for row in a {
    row[0] += 2
    row.append(row[0])
    row.reverse()
}
print(a)
""", "[[3, 2, 3], [5, 4, 5]]\n")

    def test_loans_cannot_be_invalidated(self):
        for statement in ["a.clear()", "a[0] = []", "a.pop()", "a[0].append(7)", "a[0].clear()"]:
            with self.subTest(statement=statement):
                self.reject(f"a = [[1, 2]]\nfor x in a[0] {{ {statement}; print(x) }}", "borrowed")
        self.reject("a = [[1]]\nfor row in a { for x in row { row.append(x) } }", "borrowed")
        self.reject("a = [[1]]\nfor row in a { for x in row { a[0] = [x] } }", "borrowed")
        self.reject("let a = [[1]]\nfor row in a { for x in row { x++ } }", "immutable")
        self.reject("a = [[1]]\nb = a\nb[0][0] = 2\nprint(a)", "moved")

    def test_field_iteration_and_nested_invariants(self):
        self.output("""struct Box { list(list(int)) xs }
a = Box([[1,2],[3]])
a.xs[1].append(4)
a.xs[0][0] = 6
for row in a.xs { row.append(7); for cell in row { cell++ } }
for x in a.xs[0] { x++ }
print(a.xs)
""", "[[8, 4, 9], [4, 5, 8]]\n")
        head = """struct Box { list(list(int)) xs; invariant xs.len()>0 && xs[0].len()>0 && xs[0][0]>0 }
struct Outer { Box box }
a = Outer(Box([[1,2], [3]]))
"""
        for action in ["a.box.xs[0][0] = 0", "a.box.xs[0].clear()", "a.box.xs[0].remove(0); a.box.xs[0].pop()",
                       "for row in a.box.xs { for cell in row { cell = 0 } }",
                       "for cell in a.box.xs[0] { cell-- }", "stream(a.box.xs[0][0], 0)"]:
            with self.subTest(action=action):
                self.source(head + action + "\nprint(a.box.xs)")
                self.assertIn(b"InvariantFailed", self.command("run", status=1).stderr)
        self.reject(head + "for x in a.box.xs[0] { a.box.xs = []; print(x) }", "borrowed")
        self.reject(head.replace("a = Outer", "let a = Outer") + "a.box.xs[0].clear()", "immutable")

    def test_scoped_allocations_cannot_be_attached_to_outer_paths(self):
        for code in ["apply (alloc = arena) { a[0].append(8) }",
                     "for row in a { apply (alloc = arena) { row.append(8) } }",
                     "for row in a { for x in row { apply (alloc = arena) { x += 2 } } }",
                     "for row in a { apply (alloc = arena) { stream(row[0], 9) } }"]:
            with self.subTest(code=code):
                self.reject("a = [[1,2],[3]]\n" + code + "\nprint(a)", "may escape")

    def test_streaming_writes_use_leaf_type_and_owner(self):
        self.reject("list(list(int8)) a = [[1]]\nstream(a[0][0],5)", "stream requires")
        self.reject("a = [[1]]\nstream(a[0], [2])", "stream requires")
        self.output("""a = [[1,2],[3]]
b = copy(a)
stream(a[0][-1],42)
for row in a { stream(row[0], 4) }
list(list(float)) floats = [[1.5,2.0]]
stream(floats[-1][-1], 7.25)
print(a,b,floats)
""", "[[4, 42], [4]] [[1, 2], [3]] [[1.5, 7.25]]\n")
        self.assertIn(b"movnti, sfence through 1", self.command("lower").stdout)
        self.assertIn(b"movnti", self.command("build", "--asm").stdout)
        for index in ["[5][0]", "[0][4]"]:
            self.source("rhs() { print(22); return 3 }\na = [[1]]\nstream(a" + index + ", rhs())")
            result = self.command("run", status=1)
            self.assertIn(b"OutOfBounds", result.stderr)
            self.assertEqual(result.stdout, b"")

    def test_only_proven_iteration_indices_lose_outcomes(self):
        self.reject("""wrap int total(list(list(wrap int)) rows, int n) {
    wrap int sum = 0
    for row in rows { for x in row { sum += x; sum += row[n] } }
    return sum
}
list(list(wrap int)) m = [[1,2]]
print(total(m, 2))
""", "add 'panic'")

    def test_dimension_limit_and_shape_diagnostics(self):
        deep = "[" * 16 + "1" + "]" * 16
        self.output(f"m = {deep}\nm{'[-1]' * 16}++\nprint(m)", deep.replace("1", "2") + "\n")
        self.reject(f"print([{deep}])", "list nesting exceeds")
        self.reject("list(" * 17 + "int" + ")" * 17 + " m = []", "list nesting exceeds")
        self.reject("a = [[1]]\na[0].append([2])", "cannot convert")
        self.reject("a = [[1]]\na[0][0] = [2]", "cannot convert")
        self.reject("a = [[1]]\na[0][0][0] = 2", "mutable list")

    def test_negative_indices_strided_views_and_aliases(self):
        self.output("""a = [[1,2], [3,4], [5,6], [7,8]]
b = a[:]
c = b[0][:]
b[-1][0] = -7
b[0].extend(b[0])
c[1] = 17
print(a, b, c)
""", '[[1, 2], [3, 4], [5, 6], [7, 8]] [[1, 2, 1, 2], [3, 4], [5, 6], [-7, 8]] [1, 17]\n')
        self.output("""xs = [[1,2],[3,4]]
xs[1] = xs[0]
xs[0][0] = 99
print(xs)
""", "[[99, 2], [1, 2]]\n")

    def test_index_evaluation_order_and_failure(self):
        self.output("""at(int n) { print(n); return n }
rows = [[[0,1]]]
rows[at(0)][at(0)][at(1)] += at(3)
print(rows)
""", "0\n0\n1\n3\n[[[0, 4]]]\n")
        for instruction in ["a[1][0] = rhs()", "a[0][1] = rhs()", "a[-2][0] += rhs()",
                            "a[3].append(rhs())", "a[0].remove(-2)", "a[0].pop(1)"]:
            with self.subTest(instruction=instruction):
                self.source(f"rhs() {{ print(99); return 7 }}\na = [[1]]\n{instruction}\n")
                result = self.command("run", status=1)
                self.assertEqual(result.stdout, b"")
                self.assertIn(b"panic at line 3: OutOfBounds", result.stderr)
        self.fails("i = -1\na = [[1]]\na[i][0] = 0", "OutOfBounds")

    def test_tight_heap_unique_and_shared_paths(self):
        self.output("""tight() heap(128) {
    a = [[1,2,3,4,5,6,7,8,9]]
    for i in 0..8 { a[0][i] += 1 }
    print(a)
}
tight()
""", "[[2, 3, 4, 5, 6, 7, 8, 9, 10]]\n")
        self.output("""alter(list(list(int)) a) heap(0) {
    a[0][0] = 55
    return a
}
orig = [[1, 2]]
match alter(orig) { ok(m) => print(m) err(e) => print(e) }
print(orig)
""", "OutOfMemory\n[[1, 2]]\n")

    def test_path_calls_preserve_registers(self):
        self.output("""test_matrix(int n) {
    ebx int x = n
    r12d int y = n + 1
    r13d int z = n + 2
    edi int i = 0
    r8d int j = 1
    r9d int k = 2
    r10d int a = 3
    r11d int b = 4
    rows = [[1,2], [3,4]]
    rows[i][j] = x
    rows[j].append(y)
    rows[i].insert(0, z)
    print(rows, x, y, z, i, j, k, a, b)
}
test_matrix(17)
""", "[[19, 1, 17], [3, 4, 18]] 17 18 19 0 1 2 3 4\n")

    def test_read_only_loops_hoist_the_row(self):
        self.source("""wrap int total(list(list(wrap int)) rows) {
    wrap int sum = 0
    for row in rows { for x in row { sum += x } }
    return sum
}
list(list(wrap int)) m = [[1,2], [3,4]]
print(total(m))
""")
        self.assertEqual(self.command("run").stdout, b"10\n")
        lower = self.command("lower").stdout.split(b"wrap int total(")[1].split(b"\n\n")[0]
        self.assertIn(b"cursor load", lower)
        self.assertEqual(lower.count(b"rt_get"), 1)

    def test_incremental_cache_keys_include_all_levels(self):
        for depth in [1, 2, 4, 1, 4]:
            kind = "list(" * depth + "int" + ")" * depth
            data = "[" * depth + "2" + "]" * depth
            self.source(f"{kind} identity({kind} xs) {{ return xs }}\n"
                        f"v = identity({data})\nv{'[0]' * depth} += 5\nprint(v)\n")
            cached = self.command("build", "--asm", "-j4").stdout
            binary = (self.work / "main").read_bytes()
            self.assertEqual(cached, self.command("build", "--asm", "--no-cache", "-j1").stdout)
            self.assertEqual(binary, (self.work / "main").read_bytes())
            self.assertEqual(self.command("run").stdout.decode(), data.replace("2", "7") + "\n")

    def test_randomized_operations(self):
        rng = random.Random(571502)
        for trial in range(10):
            a = [[rng.randint(-100, 100) for _ in range(4)] for _ in range(8)]
            b = copy.deepcopy(a)
            lines = [f"a = {a}", "b = copy(a)"]
            expected = []
            for _ in range(100):
                name, rows = rng.choice([("a", a), ("b", b)])
                i = rng.randrange(-len(rows), len(rows))
                row = rows[i]
                arg = rng.randrange(-100, 100)
                op = rng.choice(["append", "reverse", "extend", "sort", "clear", "replace", "insert"] +
                                (["pop", "increment", "remove"] if row else []))
                if op == "replace":
                    other = rng.randrange(len(rows))
                    rows[i] = rows[other][:]
                    lines.append(f"{name}[{i}] = {name}[{other}]")
                elif op == "increment":
                    j = rng.randrange(-len(row), len(row))
                    row[j] += arg
                    lines.append(f"{name}[{i}][{j}] += {arg}")
                elif op in ("pop", "remove"):
                    j = rng.randrange(-len(row), len(row))
                    expected.append(str(row.pop(j)))
                    lines.append(f"print({name}[{i}].{op}({j}))")
                elif op == "insert":
                    j = rng.randrange(len(row) + 1)
                    row.insert(j, arg)
                    lines.append(f"{name}[{i}].insert({j}, {arg})")
                else:
                    args = [arg] if op == "append" else [[arg, -arg]] if op == "extend" else []
                    getattr(row, op)(*args)
                    lines.append(f"{name}[{i}].{op}({', '.join(map(str, args))})")
            lines.extend(["print(a)", "print(b)"])
            with self.subTest(trial=trial):
                self.output("\n".join(lines), "\n".join([*expected, str(a), str(b), ""]))
