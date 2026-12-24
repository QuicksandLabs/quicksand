// TARGETS: x86-64
// CHECK: <rt_set_unique_whole_text>
// CHECK: <rt_set_unique_whole_text16>
noinline edit(str a, str b) {
    mutable(str) text = a + b
    text[1] = 90
    print(text)
    mutable(utf16) wide = utf16(text)
    wide[-1] = 89
    print(wide)
}
edit("a","bc")
