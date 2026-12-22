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
            (name + "f(str s) {\n    let Name n = s\n    return n\n}\nprint(f(\"x\"))",
             "converting str to Name requires a checked cast, such as (Name) value"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)

    def test_failed_cast_panics_at_the_cast(self):
        self.fails(PORT + "to_port(int n) {\n    return (Port) n\n}\nprint(to_port(70000))", "InvariantFailed")

    def test_rejections(self):
        for source, message in [
            (PORT + "open_port(Port p) { print(p) }\nopen_port(0)", "0 does not meet the condition of Port"),
            (PORT + "let Port p = Port(70000)", "70000 does not meet the condition of Port"),
            (PORT + "f(int n) {\n    let Port p = n\n    return p\n}\nprint(f(3))",
             "converting int to Port requires a checked cast, such as (Port) value"),
            (PORT + "mut Port p = 80\np += 1", "converting int to Port requires a checked cast"),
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
