// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: rt_view_borrowed_words
// CHECK x86-64: cmova rcx, rdx

read_windows(int n) {
    readings = [i * 2 for i in 1..n]
    window = readings[1:5]
    inside = window[1:]
    print(window, inside, inside.sum())
}
read_windows(7)
