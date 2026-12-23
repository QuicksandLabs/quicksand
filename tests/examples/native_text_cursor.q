// TARGETS: x86-64 aarch64 riscv64
// EXPECT: bytesum: no alloc
// EXPECT: widesum: no alloc
noinline bytesum(str text) {
    wrap int total = 0
    for c in text { total += (wrap int)c }
    return total
}
noinline widesum(utf16 text) {
    wrap int total = 0
    for c in text { total += (wrap int)c }
    return total
}
print(bytesum("abc"), widesum(utf16("é😀")))
