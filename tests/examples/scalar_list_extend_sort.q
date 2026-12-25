// TARGETS: x86-64
// CHECK: rt_extend_unique_packed_list
// CHECK: rt_sort_unique_packed32
scan(int start) {
    samples = [5, 3, 2, 4, 1, 6]
    selected = samples[start:]
    selected.extend(selected)
    selected.sort()
    print(samples, selected)
}
scan(2)
