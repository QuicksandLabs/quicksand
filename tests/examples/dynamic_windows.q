// TARGETS: x86-64
// CHECK: rt_snapshot_unique_span
// CHECK: rt_clone_unique_packed
scan(int n, int start) {
    values = [i for i in 1..n]
    selected = values[start:]
    snapshot = copy(selected)
    selected[0] = 0
    selected.append(5)
    print(values, snapshot, selected, selected.sum())
}
scan(7, 2)
scan(7, 3)
