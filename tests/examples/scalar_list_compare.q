// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: rt_compare_cc_i32
// CHECK x86-64: rt_compare_cc_i32
scan(int start) {
    values = [1, 2, 3, 4, 5, 6]
    left = values[1:5]
    right = values[start:]
    print(values != right, left != right)
}
scan(2)
