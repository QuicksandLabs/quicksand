// TARGETS: x86-64
// CHECK: rt_extend_dynamic_slice_view
// CHECK: rt_sort_dynamic_slice32
scan(int step) {
    samples = [5, 3, 2, 4, 1, 6]
    selected = samples[::step]
    selected.extend(selected)
    selected.sort()
    print(samples, selected)
}
scan(2)
