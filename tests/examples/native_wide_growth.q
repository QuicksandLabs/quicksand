// TARGETS: x86-64 aarch64 riscv64
// EXPECT: grow: frame <= 256

noinline grow(bool choose) {
    mut str base = "é"
    if choose { base = "東京" }
    let initial = utf16(base)
    mut growable(utf16) text = initial
    let saved = copy(text)
    text += initial
    print(saved, text, text.len(), sep="|")
}
grow(false)
grow(true)
