// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_sum_packed
noinline scan(list(int) values) { return values.sum() }
noinline relay(list(int) values) {
    saved = values
    return scan(saved)
}
run(int n) {
    values = [i for i in 1..n]
    print(relay(values), values.len())
}
run(5)
