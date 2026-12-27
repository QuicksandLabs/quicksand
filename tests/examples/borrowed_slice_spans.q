// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_count_packed_i32
noinline inspect(list(int) values) {
    print(values, values.len(), values.count(3), values.sum())
}
noinline second(list(int) values) { return values[1] }
noinline relay(list(int) values) { inspect(values) }
run(int n, int start) {
    values = [i for i in 1..n]
    print(second(values[-3:]))
    relay(values)
    relay(values[-3:])
    relay(values[start:])
    relay(values[2:2])
}
run(5,2)
