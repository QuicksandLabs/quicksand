// TARGETS: x86-64 aarch64 riscv64
// EXPECT: length: no alloc

noinline choose(bool flag) {
    if flag { return "東京" }
    return "hé𐐨"
}
noinline widen(str text) { return utf16(text) }
noinline length(utf16 text) { return text.len() }
noinline narrow(utf16 text) { return str(text) }
noinline display(bool flag) {
    wide = widen(choose(flag))
    print(length(wide), narrow(wide), sep="|")
}
display(false)
display(true)
