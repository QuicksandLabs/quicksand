// TARGETS: x86-64
// CHECK: rt_extend_slice_view
// CHECK: rt_sort_slice32
scan(int start) {
    samples = [5, 3, 2, 4, 1, 6]
    selected = samples[start:]
    selected.extend(selected)
    selected.sort()
    print(samples, selected)
}
scan(2)
