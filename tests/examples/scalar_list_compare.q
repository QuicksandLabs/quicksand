// TARGETS: x86-64
// CHECK: rt_compare_pv_i32
// CHECK: rt_compare_vv_i32
scan(int start) {
    values = [1, 2, 3, 4, 5, 6]
    left = values[1:5]
    right = values[start:]
    print(values != right, left != right)
}
scan(2)
