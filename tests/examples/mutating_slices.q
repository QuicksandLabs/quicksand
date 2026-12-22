// TARGETS: x86-64
// CHECK: rt_set_slice

window(int n) {
    values = [i for i in 1..n]
    selected = values[1:4]
    snapshot = copy(selected)
    selected[0] = 40
    selected.append(9)
    print(values, snapshot, selected)
}
window(5)
