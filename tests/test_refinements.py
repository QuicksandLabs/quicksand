from support import CompilerCase


PORT = "type Port = int where 1 <= self && self <= 65535\n"


class RefinementTypes(CompilerCase):
    def test_casts_constants_and_base_uses(self):
        self.output(PORT + """
dataclass Server { str host; Port port }
open_port(Port p) { return p + 1 }
to_port(int n) { return (Port) n }
twice(long long x) { return x * 2 }
let Port web = 80
mut list(Port) ports = [8080, web, to_port(443)]
ports.sort()
print(open_port(8080), to_port(22), twice(web), web == 80, f"port {web}")
print(ports, 443 in ports, ports.max(), sum(p for p in ports))
print(Server("db", 5432), Port(9) * 2, (double) web)
match to_port(0) {
    ok(p) => print("accepted", p)
    panic(InvariantFailed _) => print("refused 0")
}
""", "8081 22 160 true port 80\n[80, 443, 8080] true 8080 8603\nServer(host=db, port=5432) 18 80.0\nrefused 0\n")

    def test_other_number_bases(self):
        self.output("""
type Ratio = double where 0.0 <= self && self <= 1.0
type Even = long long where self % 2 == 0
type Small = unsigned char where self < 200
let Ratio half = 0.5
let Even e = 10
let Small b = 199
doubled(int x) { return (Even) (x * 2) }
print(half * 3.0, e + 1, b, doubled(21))
""", "1.5 11 199 42\n")

    def test_string_bases(self):
        name = "type Name = str where self.len() > 0 && self.len() <= 8\n"
        self.output(name + """
greet(Name n) { return f"<{n.upper()}> {n.len()} " + n + "!" }
read(str s) { return (Name) s }
let raw = "benjamin"
let list(Name) names = ["dee", (Name) raw, read("cy")]
print(greet("ana"), names, names[0] == "dee")
match read("") {
    ok(n) => print(n)
    panic(InvariantFailed _) => print("empty refused")
}
""", "<ANA> 3 ana! [dee, benjamin, cy] true\nempty refused\n")
        for source, message in [
            (name + 'let Name n = "toolongname"', '"toolongname" does not meet the condition of Name'),
            (name + "f(str s) {\n    let Name n = s\n    return n\n}\nfor w in [\"x\", \"\"] { print(f(w)) }",
             "cannot prove that this str meets the condition of Name here"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_proven_conversions_need_no_cast(self):
        self.output(PORT + """
type Name = str where self.len() > 0
type Small = int where self < 100
open_port(Port p) { return p }
check(int n, str s) {
    mut total = 0
    if n >= 1 && n <= 65535 { total += open_port(n) }
    if n > 0 && n < 50 {
        let Port a = n
        let Small b = a
        total += b
    }
    if s.len() > 0 {
        let Name word = s
        print(word)
    }
    return total
}
mut Port p = 80
p += 1
for n in [7, 0, 70000] { print(check(n, "w" if n > 0 else "")) }
print(p)
""", "w\n14\n0\nw\n0\n81\n")

    def test_refined_and_base_values_join(self):
        self.output(PORT + """
open_port(Port p) { return p }
g(int n) {
    if n >= 1 && n <= 65535 { return open_port(n) }
    return 0
}
pick(bool c) {
    let Port p = 80
    return p if c else 0
}
print(g(5), g(0), pick(true), pick(false))
""", "5 0 80 0\n")

    def test_failed_cast_panics_at_the_cast(self):
        self.fails(PORT + "to_port(int n) {\n    return (Port) n\n}\nprint(to_port(70000))", "InvariantFailed")

    def test_rejections(self):
        for source, message in [
            (PORT + "open_port(Port p) { print(p) }\nopen_port(0)", "0 does not meet the condition of Port"),
            (PORT + "let Port p = Port(70000)", "70000 does not meet the condition of Port"),
            (PORT + "f(int n) {\n    let Port p = n\n    return p\n}\nfor v in [3, 0] { print(f(v)) }",
             "cannot prove that this int meets the condition of Port here, check it first or use a checked cast"),
            (PORT + "mut Port p = 65535\np += 1", "cannot prove that this int meets the condition of Port"),
            ("type X = int where self + 1\nlet X v = 3", "condition requires bool"),
            ("type X = bool where self\n", "refinement types over bool"),
            ("type X = int | double where self > 0\n", "a refinement type needs a single base type"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_formatting_round_trips(self):
        self.source(PORT + "let Port p = 80\nprint(p)\n")
        self.command("fmt", "--check", "main.q")
        self.assertEqual(self.command("run").stdout, b"80\n")


IDS = "distinct type UserId = int where self > 0\ndistinct type OrderId = int where self > 0\n"


class DistinctTypes(CompilerCase):
    def test_casts_and_base_uses(self):
        self.output(IDS + """
distinct type Meters = double
refund(OrderId o) { return o + 1 }
twice(long long x) { return x * 2 }
let user = (UserId) 7
let list(OrderId) orders = [(OrderId) 42, (OrderId) user]
let Meters m = (Meters) 2.5
print(refund(orders[0]), refund(orders[1]), twice(user), user == 7, m * 2.0, orders)
""", "43 8 14 true 5.0 [42, 7]\n")

    def test_rejections(self):
        refund = "refund(OrderId o) { print(o) }\n"
        for source, message in [
            (IDS + refund + "let user = (UserId) 7\nrefund(user)",
             "UserId becomes OrderId only by a cast, such as (OrderId) value"),
            (IDS + refund + "refund(5)", "int becomes OrderId only by a cast"),
            (IDS + "let list(OrderId) orders = [1]", "int becomes OrderId only by a cast"),
            (IDS + "let o = (OrderId) 0", "0 does not meet the condition of OrderId"),
            ("distinct type Flags = list(int)\n", "refinement types over list(int)"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)


BOUNDED = """comptime Bounded(generic T, T low, T high) type {
    return T where low <= self && self <= high
}
"""


class ComptimeTypeFunctions(CompilerCase):
    def test_bounded_types(self):
        self.output(BOUNDED + """
comptime Short(int n) type {
    return str where self.len() <= n
}
type Percent = Bounded(int, 0, 100)
type Hour = Bounded(int, 0, 23)
type Unit = Bounded(double, 0.0, 1.0)
type Code = Short(3)
show(Percent p, Hour h) { return p + h }
to_hour(int x) { return (Hour) x }
let n = 7
let Unit u = 0.25
let Code c = "abc"
print(show(50, 23), show((Percent) n, to_hour(n * 3)), u * 2.0, c)
match to_hour(24) {
    ok(h) => print(h)
    panic(InvariantFailed _) => print("24 is not an hour")
}
""", "73 28 0.5 abc\n24 is not an hour\n")

    def test_rejections(self):
        for source, message in [
            (BOUNDED + "type Percent = Bounded(int, 0, 100)\nshow(Percent p) { print(p) }\nshow(150)",
             "150 does not meet the condition of Percent"),
            (BOUNDED + "type P = Bounded(int, 0)\n", "'Bounded' needs more arguments"),
            (BOUNDED + "type P = Bounded(int, 0, 1, 2)\n", "too many arguments for 'Bounded'"),
            (BOUNDED + "f(int n) { return n }\ntype P = Bounded(int, 0, f(3))\nlet P x = 1\nprint(x)",
             "comptime requires a deterministic constant expression"),
            (BOUNDED + "distinct type Id = Bounded(long long, 1, 999)\nlet Id j = 6",
             "int becomes Id only by a cast"),
            ("comptime Sorted(generic T) type {\n    return list(T) where self.is_sorted()\n}\ntype S = Sorted(int)\n",
             "a comptime type function result built from a generic parameter"),
            ("comptime square(int n) int {\n    return n * n\n}\n", "comptime"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
