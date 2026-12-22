// TARGETS: x86-64
// CHECK: rt_move_view_strided_packed
// CHECK: rt_view_strided_slice

read_windows(int n) {
    readings = [i * 2 for i in 1..n]
    alternate = readings[1::2]
    backwards = alternate[::-1]
    print(alternate, backwards, backwards.sum())
}
read_windows(7)
