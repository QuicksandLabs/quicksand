// TARGETS: x86-64
// CHECK: rt_snapshot_unique_span
// CHECK: rt_print_packed_i32

sample_window(int n) {
    values = [i * 2 for i in 1..n]
    sample = values[1:5]
    first_half = sample[:2]
    values[1] = 99
    print("live:", values[1], "snapshot:", sample)
    print(first_half, first_half.sum())
}
sample_window(6)
