// TARGETS: x86-64
// CHECK: <rt_copy_packed
noinline measure(list(int) values, int needle) { return values.sum() + needle }
run(int n) {
    values = [n,n+1,n+2]
    print(measure(values,1), measure(values,2), values)
    print(measure(values,values.pop()), values)
}
run(4)
