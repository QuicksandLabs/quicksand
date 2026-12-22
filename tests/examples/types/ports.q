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
