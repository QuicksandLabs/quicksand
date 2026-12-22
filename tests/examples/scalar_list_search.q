// TARGETS: x86-64
// CHECK: rt_index_packed_i32
// CHECK: rt_count_strided_i32
// CHECK: rt_extreme_strided_i32
scan(int n, int step, int needle) {
    values = [i % 4 for i in 1..n]
    selected = values[::step]
    print(values.index(needle) ?? -1, selected.count(needle), needle in selected, selected.max() ?? -1)
}
scan(12, 2, 1)
scan(12, 2, 2)
