// TARGETS: x86-64 aarch64 riscv64
// CHECK: <sample>
struct Point { int64 x; int64 y }
struct Sample { Point p; double weight; int label }
noinline sample(int n) { return Sample(Point(n, n+1), 0.5, 7) }
run() {
    value = sample(5)
    print(value.p.x, value.p.y, value.weight, value.label)
    match sample(2147483647) {
        ok(v) => print(v.p.x)
        panic(e) => print(e, value.p.x, value.p.y, value.weight)
    }
}
run()
