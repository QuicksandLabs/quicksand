// TARGETS: x86-64 aarch64 riscv64
// CHECK: <sample>
struct Point { int x; int y }
struct Sample { Point p; double weight }
noinline sample(int n) { return Sample(Point(n, n+1), 0.5) }
noinline relay(int n) { return sample(n) }
run() {
    value = relay(5)
    print(value.p.x, value.p.y, value.weight)
    match relay(2147483647) {
        ok(v) => print(v.p.x)
        panic(e) => print(e, value.p.x, value.p.y, value.weight)
    }
}
run()
