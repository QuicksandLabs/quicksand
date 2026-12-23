// TARGETS: x86-64
// EXPECT: listen: no alloc

type Port = int where 1 <= self && self <= 65535
type Percent = double where 0.0 <= self && self <= 100.0

listen(Port p, Percent load) {
    print("listening on", p, "at", load, "percent")
    return p + 1
}

parse_port(int n) {
    return (Port) n
}

next = listen(8080, 12.5)
listen(parse_port(next), (Percent) (next / 1000.0))
match parse_port(0) {
    ok(p) => print("port", p)
    panic(InvariantFailed _) => print("0 is not a port")
}

distinct type UserId = long long where self > 0
distinct type OrderId = long long where self > 0

refund(OrderId order, UserId user) {
    print("refund order", order, "for user", user)
}

refund((OrderId) 1042, (UserId) 7)

type Host = str where self.len() > 0 && self.len() <= 253

connect(Host host, Port port) {
    print(f"connecting to {host}:{port}")
}

connect("example.org", 443)
connect((Host) "db.internal", parse_port(5432))

checked_listen(int n) {
    if n >= 1 && n <= 65535 {
        return listen(n, 0.0)
    }
    return 0
}

print(checked_listen(9000), checked_listen(0))
