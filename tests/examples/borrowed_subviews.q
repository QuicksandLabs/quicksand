// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_view_borrowed
noinline inspect(list(int) values) { print(values,values.sum()) }
noinline relay(list(int) values, int start) {
    window = values[1:]
    inspect(window[start:])
    inspect(values[-3:])
}
noinline tail_sum(list(int) values) { return values[-3:].sum() }
run(int n) {
    values = [i for i in 1..n]
    print(tail_sum(values))
    relay(values,2)
    relay(values[1:],2)
    print(values)
}
run(5)
