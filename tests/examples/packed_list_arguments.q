// TARGETS: x86-64
// CHECK: <rt_sum_packed
noinline measure(list(int) values, str label) { print(label, values.len(), values.sum()) }
run(int n) {
    values = [i for i in 1..n]
    measure(values, "values")
}
run(5)
