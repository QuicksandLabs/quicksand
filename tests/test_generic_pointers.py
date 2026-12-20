import json

from support import CompilerCase


READ = """
generic T
T read(const T *p) { return *p }
"""

PASS = """
generic T
T *pass(T *p) { return p }
"""

BOX = """
generic T
struct Box { T x }
generic T
T *part(Box(T) *p) { return &p->x }
"""

SWAP = """
generic T
swap(restrict T *a, T *b) {
    tmp = *a
    *a = *b
    *b = tmp
}
"""


class GenericPointers(CompilerCase):
    def test_infer_from_pointees(self):
        self.output(READ + """
struct Pair { int x; int y }
x = 2
y = 3.0
v = Pair(1, 2)
print(read(&x), read(&y), read(&v))
""", "2 3.0 Pair(x=1, y=2)\n")

    def test_returned_direct_and_projected(self):
        self.output(PASS + """
x = 1
xs = [2, 3]
p = pass(&x)
q = pass(&xs[0])
*p += 5
*q += 7
print(x, xs)
""", "6 [9, 3]\n")

    def test_invalidated_returned_borrow(self):
        self.reject(PASS + """
xs = [2, 3]
p = pass(&xs[0])
xs.append(4)
print(*p)
""", "borrowed element may have moved")

    def test_generic_record_pointer(self):
        self.output(BOX + """
generic T
T unbox(const Box(T) *p) { return p->x }
b = Box(3)
xs = [Box(5)]
p = part(&b)
q = part(&xs[0])
*p += 4
*q += 6
print(unbox(&b), unbox(&xs[0]))
""", "7 11\n")

    def test_nested_generic_record_pointer(self):
        self.output("""
generic T
struct Box { T x }
generic T
T *leaf(Box(Box(T)) *p) { return &p->x.x }
b = Box(Box(3))
*leaf(&b) *= 2
print(b.x.x)
""", "6\n")

    def test_generic_literal_context(self):
        self.output("""
generic T
write(T *p, T v) { *p=v }
generic T
put(T v, T *p) { *p=v }
int8 x = 2
write(&x, 3)
put(4, &x)
print(x)
""", "4\n")

    def test_local_pointer_annotation(self):
        self.output("""
generic T
next(T *p) {
    T *q = p
    *q += 1
    return *q
}
x = 5
xs = [4]
print(next(&x), next(&xs[0]))
""", "6 5\n")

    def test_restrict_call(self):
        self.output(SWAP + """
xs = [2, 5]
swap(&xs[0], &xs[1])
x = 3
swap(&x, &xs[0])
print(x, xs)
""", "5 [3, 2]\n")

    def test_restrict_violations(self):
        for call in ("swap(&x,&x)", "swap(&xs[1],&xs[1])"):
            with self.subTest(call=call):
                self.reject(SWAP + f"x=1\nxs=[2,3]\n{call}", "cannot prove 'a' and 'b' disjoint")

    def test_const_alias_overlap(self):
        self.reject("""
generic T
copy_to(T *a, const T *b) { *a = *b }
x = 2
copy_to(&x, &x)
""", "cannot prove 'a' and 'b' disjoint")

    def test_const_pointer_return(self):
        self.reject("""
generic T
const T *read_only(T *p) { return p }
x = 1
q = read_only(&x)
*q = 3
""", "cannot write through a const pointer")

    def test_const_body_write(self):
        self.reject("""
generic T
bad(const T *p) { *p = 1 }
x = 1
bad(&x)
""", "cannot write through a const pointer")

    def test_const_cannot_be_dropped(self):
        self.reject(PASS + "x=1\nconst int *q=&x\nprint(*pass(q))", "expected T *, got const int *")

    def test_pointer_pattern_must_match(self):
        self.reject(READ + "print(read(2))", "expected const T *, got int")

    def test_pointer_type_bound(self):
        self.reject("""
generic T=(int|float)
T read(T *p) { return *p }
b = true
print(read(&b))
""", "bool is not accepted by type list")

    def test_mismatched_targets(self):
        self.reject(SWAP + "x=1\ny=2.0\nswap(&x,&y)", "requires the same type")

    def test_local_escape(self):
        self.reject("""
generic T
T *bad(T x) { return &x }
print(*bad(3))
""", "cannot return a pointer into local value")

    def test_storage_and_unsupported_pointees(self):
        for source, reason in (
            ("generic T\nT get(list(T *) xs){return *xs[0]}", "borrowed pointer in a list"),
            ("generic T\nT get(dict(T *,int) xs){return 1}", "borrowed pointer in a table"),
            ("generic T\nT *bad(T x){return &x}\nxs=[1,2]\nprint(*bad(xs))", "scalar or plain record"),
        ):
            with self.subTest(source=source):
                self.reject(source, reason)

    def test_generic_signature_and_identity(self):
        self.source(PASS + "x=1\nxs=[2,3]\nprint(*pass(&x),*pass(&xs[0]))")
        query = "select signature from functions where name='pass'"
        functions = json.loads(self.command("query", "--format=json", query).stdout)
        self.assertEqual(len(functions), 1)
        self.assertIn("T *", functions[0]["signature"])
        self.assertIn("returns pointer into p", functions[0]["signature"])
        query = "select key from instances where function='pass'"
        for flags in ((), ("--no-cache",)):
            instances = json.loads(self.command("query", "--format=json", *flags, query).stdout)
            self.assertEqual(len({row["key"] for row in instances}), 2)
