from support import CompilerCase


class RangeMembership(CompilerCase):
    def test_membership_in_an_interval(self):
        self.output("""
grade(int score) {
    if score in 90..100 { return "A" }
    if score in 80..89 { return "B" }
    return "C"
}

say(int v) {
    print("eval", v)
    return v
}

print(grade(95), grade(85), grade(12), grade(101))
x = 5
print(x in 1..10, 11 in 1..10, 1.5 in 1.0..2.0, x in x..x, x in 6..4)
print(x in 1..10 && !(x in 6..9))
print(say(3) in say(1)..say(2))
""", "A B C C\ntrue false true true false\ntrue\neval 3\neval 1\neval 2\nfalse\n")

    def test_negated_interval_membership(self):
        self.output("""
outside(int n) {
    if n not in 1..4 { return 1 }
    return 0
}
say(int v) { print("eval",v); return v }
print(3 not in 1..4,9 not in 1..4,3 not in 6..4,outside(1),outside(5))
print(say(3) not in say(1)..say(2))
""", "false true true 0 1\neval 3\neval 1\neval 2\ntrue\n")

    def test_rejections(self):
        for source, message in [
            ('print("a" in 1..3)', "incompatible types int and str"),
            ("x = 5\nprint(x in 1..3 in [true])", "membership does not chain"),
            ("r = 1..3\nprint(r)", "range outside iteration"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


class ContainsMethods(CompilerCase):
    def test_in_calls_a_contains_method(self):
        self.output("""
dataclass Span { int lo; int hi
    contains(int v) { return lo <= v && v < hi }
}

class Words {
    list(str) items
    contains(str w) { return w in items }
}

dataclass Grid { int w; int h
    contains((int, int) p) { return p.0 in 0..w - 1 && p.1 in 0..h - 1 }
}

has(c, x) { return x in c }

s = Span(2, 5)
for v in [1, 2, 4, 5] {
    if v in s { print(v, "inside") } else { print(v, "outside") }
}
words = Words(["hi", "yo"])
print("hi" in words, "no" in words, "no" not in words)
g = Grid(3, 2)
print((2, 1) in g, (3, 1) in g, has(s, 3), has([1, 2], 5))
""", "1 outside\n2 inside\n4 inside\n5 outside\ntrue false true\ntrue false true false\n")

    def test_rejections(self):
        for source, message in [
            ("class A {\n    contains(int v, int w) { return true }\n}\nprint(1 in A())", "operator 'in' is not defined for int and A"),
            ("class A {\n    contains(int v) { return 1 }\n}\nprint(1 in A())", "a contains method used by 'in' must return bool"),
            ("class A {\n    contains(int v) { return true }\n}\nprint(\"x\" in A())", "cannot convert str to int"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
