from support import CompilerCase


PAIR = """
struct Pair { int x; int y }
"""

SWAP = """
swap(restrict int *a, int *b) {
    tmp = *a
    *a = *b
    *b = tmp
}
"""

INDICES = """
xs = [3, 5]
i = 0
j = 1
"""


class PointerRights(CompilerCase):
    def test_exclusive_local_last_use(self):
        self.output("""
x = 1
q = &x
restrict int *p = &x
*p += 1
print(*p)
print(*q, x)
""", "2\n2 2\n")

    def test_exclusive_local_conflicts(self):
        for action in ("print(x)", "x=3", "x+=1", "*p=x", "print(*q)", "*q=2", "x=*p"):
            with self.subTest(action=action):
                self.reject(f"""
x = 1
q = &x
restrict int *p = &x
{action}
print(*p)
""", "overlaps the live restrict pointer")

    def test_loop_exclusive_loan(self):
        self.output("""
x = 3
restrict int *p = &x
for i in 0..2 { *p += 1 }
print(x)
""", "6\n")

    def test_loop_backedge_conflict(self):
        self.reject("""
x = 3
restrict int *p = &x
for i in 0..3 { print(*p); x+=1 }
""", "overlaps the live restrict pointer")

    def test_reborrowed_parameter(self):
        self.output("""
add(int *a) {
    restrict int *p = a
    *p += 1
    return *a
}
x = 1
print(add(&x), x)
""", "2 2\n")

    def test_reborrowed_parameter_conflict(self):
        self.reject("""
add(int *a) {
    restrict int *p = a
    *a += 1
    return *p
}
x = 1
print(add(&x), x)
""", "overlaps the live restrict pointer")

    def test_all_arguments_stay_live(self):
        self.reject("""
combine(int *a, int *b) { return *a + *b }
x = 3
restrict int *p = &x
print(combine(p, &x))
""", "overlaps the live restrict pointer")

    def test_exclusive_field(self):
        self.output(PAIR + """
a = Pair(1, 2)
restrict int *p = &a.x
print(a.y)
a.y = 7
*p += 1
print(a)
""", "2\nPair(x=2, y=7)\n")

    def test_exclusive_field_conflict(self):
        for action in ("print(a)", "print(a.y)", "a.y=3", "a=Pair(1,2)"):
            with self.subTest(action=action):
                self.reject(PAIR + f"""
a = Pair(1, 2)
restrict int *p = &a.y
{action}
*p += 1
print(a)
""", "overlaps the live restrict pointer")

    def test_exclusive_element(self):
        self.output("""
xs = [1, 2]
restrict int *p = &xs[0]
print(xs[1], xs.len())
xs[1] = 5
*p += 1
print(xs)
""", "2 2\n[2, 5]\n")

    def test_exclusive_element_conflict(self):
        for action in ("print(xs)", "print(xs[0])", "xs[0]=1", "q=&xs[0]; print(*q)"):
            with self.subTest(action=action):
                self.reject(f"""
xs = [1, 2]
restrict int *p = &xs[0]
{action}
print(*p)
""", "overlaps the live restrict pointer")

    def test_exclusive_list_in_record(self):
        for action in ("print(x)", "y=x; print(y)", "print(x.xs[0])"):
            with self.subTest(action=action):
                self.reject(f"""
struct Group {{ int id; list(int) xs }}
x = Group(1, [4, 5])
restrict int *p = &x.xs[0]
{action}
print(*p)
""", "overlaps the live restrict pointer")

    def test_exclusive_row_projections(self):
        self.output(PAIR + """
xs = [Pair(1, 2), Pair(3, 4)]
restrict int *p = &xs[0].x
print(xs[0].y, xs[1].x)
*p += 1
print(xs)
""", "2 3\n[Pair(x=2, y=2), Pair(x=3, y=4)]\n")

    def test_exclusive_row_conflict(self):
        for place in ("xs", "xs[0]", "xs[0].x"):
            with self.subTest(place=place):
                self.reject(PAIR + f"""
xs = [Pair(1, 2), Pair(3, 4)]
restrict int *p = &xs[0].x
print({place})
*p += 1
""", "overlaps the live restrict pointer")

    def test_disjoint_byte_ranges(self):
        self.output(PAIR + """
a = Pair(1, 2)
xs = [a]
print(disjoint(&a.x, &a.y), disjoint(&a, &a.y), disjoint(&a.x, &a))
print(disjoint(&xs[0].x, &xs[0].y), disjoint(&xs[0], &xs[0].y))
print(disjoint(&a.x, &xs[0].x))
""", "true false false\ntrue false\ntrue\n")

    def test_disjoint_normalizes_negative_indices(self):
        self.output("""
xs = [1, 2]
print(disjoint(&xs[0], &xs[1]), disjoint(&xs[1], &xs[-1]))
""", "true false\n")

    def test_disjoint_requires_pointers(self):
        for args in ("", "&x", "&x, &x, &x", "x, &x", "&x, x"):
            with self.subTest(args=args):
                self.reject(f"x=1\nprint(disjoint({args}))", "expects two pointers")

    def test_restrict_literal_indices(self):
        self.output(SWAP + "xs=[2,3]\nswap(&xs[0],&xs[1])\nprint(xs)", "[3, 2]\n")
        self.output(SWAP + "int xs[2]=[2,3]\nswap(&xs[0],&xs[-1])\nprint(xs)", "[3, 2]\n")

    def test_restrict_unproven_indices(self):
        for args in ("&xs[0], &xs[0]", "&xs[1], &xs[-1]", "&xs[i], &xs[j]"):
            with self.subTest(args=args):
                self.reject(SWAP + INDICES + f"swap({args})", "cannot prove 'a' and 'b' disjoint")

    def test_index_guard(self):
        for action in (
            "if i!=j {swap(&xs[i],&xs[j])}",
            "if i==j {} else {swap(&xs[i],&xs[j])}",
            "assert disjoint(&xs[i],&xs[j]); swap(&xs[i],&xs[j])",
            "p=&xs[i]; q=&xs[j]; assert disjoint(p,q); swap(p,q)",
        ):
            with self.subTest(action=action):
                self.output(SWAP + INDICES + action + "\nprint(xs)", "[5, 3]\n")

    def test_invalid_index_guard(self):
        for action in (
            "if i!=j {j=i; swap(&xs[i],&xs[j])}",
            "if i!=j {p=&j; *p=i; swap(&xs[i],&xs[j])}",
            "if i!=j {}; swap(&xs[i],&xs[j])",
            "if i==j {swap(&xs[i],&xs[j])}",
            "if i!=j {write(&j,i); swap(&xs[i],&xs[j])}",
            "assert disjoint(&xs[i],&xs[j]); i=j; swap(&xs[i],&xs[j])",
        ):
            with self.subTest(action=action):
                self.reject(SWAP + "write(int *p, int v){*p=v}\n" + INDICES + action,
                            "cannot prove 'a' and 'b' disjoint")

    def test_guard_on_local_borrow(self):
        self.output(INDICES + """
if i != j {
    restrict int *p = &xs[i]
    xs[j] = 6
    *p += 2
}
print(xs)
""", "[5, 6]\n")

    def test_checked_pointer_parameter(self):
        source = SWAP + """
relay(int *a, int *b) { assert disjoint(a, b); swap(a, b) }
x = 1
y = 2
"""
        self.output(source + "relay(&x,&y)\nprint(x,y)", "2 1\n")
        self.fails(source + "relay(&x,&x)", "AssertionFailed")
        self.output(source + "xs=[1,2]\nrelay(&xs[0],&xs[1])\nprint(xs)", "[2, 1]\n")
        self.fails(source + "xs=[1,2]\nrelay(&xs[-1],&xs[1])", "AssertionFailed")

    def test_disjoint_panic(self):
        self.fails(SWAP + INDICES + """
j = 0
assert disjoint(&xs[i], &xs[j])
swap(&xs[i], &xs[j])
""", "AssertionFailed")

    def test_const_overlap_with_mutable_element(self):
        self.reject("""
adjust(const int *a, int *b) { *b += *a }
xs = [1, 2]
adjust(&xs[1], &xs[1])
""", "cannot prove 'a' and 'b' disjoint")
