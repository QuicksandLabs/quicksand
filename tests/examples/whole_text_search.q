// TARGETS: x86-64
// CHECK: rt_find_whole
// CHECK: rt_count_whole
// CHECK: rt_contains_whole
scan(int mode) heap(0) {
    text = "ababa"
    if mode < 0 { text = "xyz" }
    needle = "aba"
    print(text.index(needle) ?? -1, text.count(needle), needle in text)
}
scan(1)
scan(-1)
