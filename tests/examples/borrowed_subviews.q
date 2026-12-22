// TARGETS: x86-64
// CHECK: <rt_view_borrowed
noinline inspect(list(int) values) { print(values,values.sum()) }
noinline relay(list(int) values, int step) {
    window = values[1:]
    inspect(window[::step])
    inspect(values[::-2])
}
noinline reverse_only(list(int) values) { return values[::-2].sum() }
run(int n) {
    values = [i for i in 1..n]
    print(reverse_only(values))
    relay(values,2)
    relay(values[::-1],2)
    print(values)
}
run(5)
