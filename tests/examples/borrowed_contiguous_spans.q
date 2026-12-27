// TARGETS: x86-64 aarch64 riscv64
// EXPECT: run: alloc
// CHECK x86-64: <rt_sum_packed
noinline measure(list(int) values) { return values.sum() }
noinline relay(list(int) values) {
    saved = values
    return measure(saved)
}
run(int n) {
    values = [i for i in 1..n]
    window = values[1:4]
    print(relay(values), relay(window), relay(window[1:2]), relay(values[2:2]))
    values[2] = 99
    print(relay(window), values)
}
run(5)
