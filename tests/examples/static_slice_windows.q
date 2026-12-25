// TARGETS: x86-64
// CHECK: rt_view_borrowed_words
// CHECK: rt_view_borrowed_words

read_windows(int n) {
    readings = [i * 2 for i in 1..n]
    window = readings[1:5]
    inside = window[1:]
    print(window, inside, inside.sum())
}
read_windows(7)
