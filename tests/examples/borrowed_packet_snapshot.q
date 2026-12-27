// TARGETS: x86-64 aarch64 riscv64
// EXPECT: run: alloc
// CHECK-FN x86-64: run
noinline measure(list(int) values, int needle) { return values.sum() + needle }
run(int n) {
    values = [n,n+1,n+2]
    print(measure(values,1), measure(values,2), values)
    print(measure(values,values.pop()), values)
}
run(4)
// CHECK-NOT x86-64: <rt_copy_packed
// CHECK x86-64: <rt_new_unique_packed
// CHECK-NOT x86-64: <rt_copy_packed
// CHECK x86-64: <rt_pop_packed
// CHECK-NOT x86-64: <rt_copy_packed
// CHECK x86-64: <rt_drop_unique_packed
// CHECK-NOT x86-64: <rt_copy_packed
