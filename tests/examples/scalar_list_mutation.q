// TARGETS: x86-64
// CHECK: rt_snapshot_unique_span
// CHECK: rt_insert_unique_packed
// CHECK: rt_remove_unique_packed
// CHECK: rt_reverse_unique_packed
scan(int n, int start) {
    samples = [i for i in 1..n]
    selected = samples[start:]
    selected.insert(1, 99)
    removed = selected.remove(-1)
    selected.reverse()
    print(samples, selected, removed)
    popped = selected.pop()
    print(popped, selected)
}
scan(7, 2)
