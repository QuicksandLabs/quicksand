// TARGETS: x86-64 aarch64 riscv64
// EXPECT: display: frame <= 272

noinline display(bool second) {
    mut str label = "hé𐐨"
    if second { label = "東京" }
    let wide = utf16(label)
    let saved = wide
    let narrow = str(saved)
    print(wide.len(), narrow.len(), wide, sep="|")
}
display(false)
display(true)
