// TARGETS: x86-64
// CHECK: rt_move_view_packed
// CHECK: rt_view_slice

read_windows(int n) {
    readings = [i * 2 for i in 1..n]
    window = readings[1:5]
    inside = window[1:]
    print(window, inside, inside.sum())
}
read_windows(7)
