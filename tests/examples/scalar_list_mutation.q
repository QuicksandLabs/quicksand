// TARGETS: x86-64
// CHECK: rt_insert_dynamic_slice
// CHECK: rt_remove_dynamic_slice
// CHECK: rt_reverse_dynamic_slice
scan(int n, int step) {
    samples = [i for i in 1..n]
    selected = samples[::step]
    selected.insert(1, 99)
    removed = selected.remove(-1)
    selected.reverse()
    print(samples, selected, removed)
    popped = selected.pop()
    print(popped, selected)
}
scan(7, 2)
