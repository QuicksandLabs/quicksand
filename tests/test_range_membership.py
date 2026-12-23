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

    def test_rejections(self):
        for source, message in [
            ('print("a" in 1..3)', "incompatible types int and str"),
            ("x = 5\nprint(x in 1..3 in [true])", "membership does not chain"),
            ("r = 1..3\nprint(r)", "range outside iteration"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
