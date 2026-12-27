// TARGETS: x86-64 aarch64 riscv64
// EXPECT: scan: alloc
// CHECK x86-64: rt_index_packed_i32
// CHECK x86-64: rt_count_packed_i32
// CHECK x86-64: rt_extreme_packed_i32
scan(int n, int start, int needle) {
    values = [i % 4 for i in 1..n]
    selected = values[start:]
    print(values.index(needle) ?? -1, selected.count(needle), needle in selected, selected.max() ?? -1)
}
scan(12, 2, 1)
scan(12, 2, 2)
