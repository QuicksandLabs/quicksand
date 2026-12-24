// TARGETS: x86-64 aarch64 riscv64
// CHECK: <sample_value>
struct Point { int x; int y }
struct Sample { Point p; double weight }
noinline sample_value(Sample sample) { return (double)(sample.p.x + sample.p.y) * sample.weight }
noinline adjust(Point p) { p.x += 4; return p.x + p.y }
run() {
    point = Point(3, 7)
    print(sample_value(Sample(point, 0.5)), adjust(point), point.x)
    match adjust(Point(2147483647, 1)) { ok(v) => print(v) panic(e) => print(e) }
}
run()
