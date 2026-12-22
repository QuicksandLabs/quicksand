// TARGETS: x86-64
// CHECK: rt_view_dynamic_packed
// CHECK: rt_set_dynamic_slice
scan(int n, int step) {
    values = [i for i in 1..n]
    selected = values[::step]
    snapshot = copy(selected)
    selected[0] = 0
    selected.append(5)
    print(values, snapshot, selected, selected.sum())
}
scan(7, 2)
scan(7, 3)
