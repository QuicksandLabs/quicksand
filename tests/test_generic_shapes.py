import json

from support import CompilerCase


PACKET = """
generic T, N
struct Packet {
    T xs[N]
    size() { return N }
    write(T value) { xs[N - 1] = value }
    last() { return xs[N - 1] }
}
"""


class GenericShapes(CompilerCase):
    def test_inference_explicit_and_contextual_sizes(self):
        self.output(PACKET + """
p = Packet([1, 2, 3])
p.write(5)
q = Packet(uint8, 4)([1, 2, 3, 4])
Packet(int, 3) r = Packet([4, 5, 6])
print(p.size(), p.last(), p.xs, sizeof(Packet(int, 3)))
print(q.size(), q.last(), q.xs, sizeof(Packet(uint8, 4)))
print(r.size(), r.last())
""", "3 5 [1, 2, 5] 12\n4 4 [1, 2, 3, 4] 4\n3 6\n")

    def test_argument_order_and_size_unification(self):
        for params, args in [("Packet(T,N) p, T q[N]", "Packet([1,2]), [3,4]"),
                             ("T q[N], Packet(T,N) p", "[3,4], Packet([1,2])")]:
            with self.subTest(params=params):
                self.output(PACKET + f"""
generic T, N
read({params}) {{ T y[N] = p.xs; return N, y[N-1], q[0] }}
print(read({args}))
""", "(2, 2, 3)\n")

    def test_unification_rejects_conflicting_sizes(self):
        for program in (
            "read(Packet(T,N) p, T q[N]) { return N }\nprint(read(Packet([1,2]), [3]))",
            "read(Packet(T,N) p, Packet(T,N) q) { return N }\na=Packet([3]);b=Packet([1,2]);print(read(a,b))",
            "struct Pair { T a[N]; T b[N] }\nx = Pair([1], [2,3])",
        ):
            with self.subTest(program=program):
                self.reject(PACKET + "generic T,N\n" + program, "same size")

    def test_forward_headers_and_nested_dimensions(self):
        self.output("""
generic T, N
read(Packet(T,N) p) { return N, p.xs[N-1] }
""" + PACKET + """
generic T, N
struct Frame { Packet(T,N) packet; size() { return N } }
generic T, N
Packet(T,N) err echo(Packet(T,N) p) { return Packet(T,N)(p.xs) }
generic T, N
make(T xs[N]) { return Frame(T,N)(Packet(T,N)(xs)) }
f = Frame(Packet([1, 2, 3]))
print(read(echo(f.packet)), f.size(), sizeof(Frame(int,3)))
print(make([4,5]).packet.xs)
""", "(3, 3) 3 12\n[4, 5]\n")

    def test_explicit_nested_application_preserves_principal_arguments(self):
        self.source("""
generic T,N
struct Packet { T xs[N] }
generic T,N
struct Frame { Packet(T,N) packet }
generic T,N
make(T xs[N]) { return Frame(T,N)(Packet(T,N)(xs)) }
generic N
fixed(uint8 xs[N]) { return Frame(uint8,N)(Packet(uint8,N)(xs)) }
generic T
fixed_two(T xs[2]) { return Frame(T,2)(Packet(T,2)(xs)) }
print(make([4,5]).packet.xs, fixed([(uint8)1,(uint8)2,(uint8)3]).packet.xs, fixed_two([6,7]).packet.xs)
""")
        self.assertEqual(self.command("run").stdout,b"[4, 5] [1, 2, 3] [6, 7]\n")
        report=self.command("check","--inference-all").stdout
        self.assertIn(b"make: algebraic result Frame(int, 2)",report)
        self.assertIn(b"fixed: algebraic result Frame(uint8, 3)",report)
        self.assertIn(b"fixed_two: algebraic result Frame(int, 2)",report)
        self.assertNotIn(b"inference gap:",report)

    def test_implicit_dimensions_are_not_types(self):
        for body in ("N x = 1; return x", "return sizeof(N)"):
            with self.subTest(body=body):
                self.reject(PACKET + """
generic T, N
read(Packet(T,N) p) { BODY }
print(read(Packet([1,2])))
""".replace("BODY", body), "size cannot be used as a type")

    def test_method_constructor_and_fixed_dimensions(self):
        self.output("""
generic T, N
class Buffer {
    T cells[N]
    Buffer(T values[N]) { cells = values }
    size() { return N }
    put(T values[N]) { cells = values }
}
a = Buffer([2, 4])
b = Buffer(uint8,3)([1, 2, 3])
b.put([9, 8, 7])
print(a.size(), a.cells, b.size(), b.cells)
""", "2 [2, 4] 3 [9, 8, 7]\n")

    def test_inline_fixed_storage_for_mutating_methods(self):
        self.output(PACKET + """
run() heap(0) {
    p = Packet([1, 2, 3])
    p.write(5)
    print(p.xs, p.size())
}
run()
""", "[1, 2, 5] 3\n")
        self.assertIn(b"inline stack storage", self.command("lower").stdout)

    def test_dynamic_interfaces_access_specialized_sizes(self):
        self.output("""
generic T, N
class Data { T xs[N]; int size() { return N } }
interface Width { int size() }
measure(dyn Width w) { return w.size() }
a = Data([1,2])
b = Data([1,2,3])
print(measure(a), measure(b))
""", "2 3\n")

    def test_bounded_string_capacity_and_actual_length(self):
        self.output("""
generic N
class Note { str[N] text; size() { return N } }
s = Note(16)("hi")
t = Note("hello")
print(s.size(), s.text, t.size(), t.text, sizeof(Note(16)))
""", "16 hi 5 hello 32\n")
        self.reject('generic N\nclass Note { str[N] text }\nx = Note("")', "requires a fixed array or string")

    def test_inferred_rows_and_worker_lifetimes(self):
        self.output(PACKET + """
work(Packet(int,3) p) { p.write(8); return p }
items = []
items.append(Packet([1, 2, 3]))
items[0].write(7)
w = thread.start(work, items[0])
other = join(w)
print(items[0].xs, other.xs)
""", "[1, 2, 7] [1, 2, 8]\n")

    def test_shape_limits_are_checked_before_layout(self):
        for argument, reason in (
            ("int,0", "positive constant"),
            ("int,2147483648", "positive constant"),
            ("uint8,268435457", "maximum object size"),
            ("int,2147483647", "maximum object size"),
            ("int,int", "requires a size"),
            ("str,2", "requires a scalar element"),
        ):
            with self.subTest(argument=argument):
                self.reject(PACKET + f"print(sizeof(Packet({argument})))", reason)
        self.reject(PACKET + "x = Packet(4,3)([1,2,3])", "requires a type")
        self.output(PACKET + "print(sizeof(Packet(uint8,16_777_216)))", "16777216\n")

    def test_measurements_disambiguate_constructors_and_size_arguments(self):
        self.output("""
generic T
struct Box { T value }
generic N
struct Bytes { uint8 values[N] }
print(sizeof(Box(3)), sizeof Box(3), sizeof(Bytes(3)), alignof(Bytes(3)))
""", "4 4 3 1\n")

    def test_queries_distinguish_dependent_instances(self):
        self.source(PACKET + """
generic T, N
repeat(Packet(T,N) p) { return sizeof(Packet(T,N)), N, p.last() }
a = Packet([2, 3])
b = Packet([2, 3, 4])
print(repeat(a), repeat(b))
""")
        query = "select types,key from instances where function='repeat'"
        for options in ((), ("--no-update",), ("--no-cache",)):
            records = json.loads(self.command("query", "--format=json", *options, query).stdout)
            self.assertEqual({row["types"][0] for row in records}, {"Packet(int, 2)", "Packet(int, 3)"})
            self.assertEqual(len({row["key"] for row in records}), 2)
        fields = json.loads(self.command("query", "--format=json", "select name,type from fields").stdout)
        self.assertIn({"name": "xs", "type": "T[N]"}, fields)
        self.assertEqual(self.command("run").stdout, b"(8, 2, 3) (12, 3, 4)\n")

    def test_warm_builds_track_shape_only_changes(self):
        for size in (2, 8, 4, 2):
            self.source(PACKET + f"""
p = Packet(uint8, {size})(0)
p.write(9)
print(p.size(), p.last(), sizeof(Packet(uint8,{size})))
""")
            self.command("build", "-j4")
            warm = (self.work / "main").read_bytes()
            self.assertEqual(self.command("run").stdout, f"{size} 9 {size}\n".encode())
            self.command("build", "--no-cache", "-j1")
            self.assertEqual(warm, (self.work / "main").read_bytes())
