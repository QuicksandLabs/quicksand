// TARGETS: x86-64
// CHECK: <rt_count_strided_i32
noinline inspect(list(int) values) {
    print(values, values.len(), values.count(3), values.sum())
}
noinline reverse_only(list(int) values) { return values[1] }
noinline relay(list(int) values) { inspect(values) }
run(int n, int step) {
    values = [i for i in 1..n]
    print(reverse_only(values[::-2]))
    relay(values)
    relay(values[::-2])
    relay(values[::step])
    relay(values[2:2])
}
run(5,2)
