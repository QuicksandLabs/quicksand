// TARGETS: x86-64 aarch64 riscv64
// EXPECT: read_long: no alloc
noinline read_long(int64 xs[2], int index) { return xs[index] }
noinline read_float(double xs[2], int index) { return xs[index] }
noinline read_flag(bool xs[2], int index) { return xs[index] }
work(int index) {
    int64 xs[2] = [-9223372036854775807,9223372036854775807]
    double ys[2] = [-0.0,3.5]
    bool zs[2] = [true,false]
    return read_long(xs,index),read_float(ys,index),read_flag(zs,index)
}
print(work(0),work(1))
match work(2) { panic(e) => print(e) ok(v) => print(v) }
print(work(0))
