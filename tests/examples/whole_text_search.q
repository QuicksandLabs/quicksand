// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc
// CHECK x86-64: rt_find_whole
// CHECK x86-64: rt_count_whole
// CHECK x86-64: rt_contains_whole
scan(int mode) heap(0) {
    text = "ababa"
    if mode < 0 { text = "xyz" }
    needle = "aba"
    print(text.index(needle) ?? -1, text.count(needle), needle in text)
}
scan(1)
scan(-1)
