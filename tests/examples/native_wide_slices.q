// TARGETS: x86-64 aarch64 riscv64
// EXPECT: cut: alloc
// CHECK x86-64: <rt_unique_clone_native_text16>
noinline cut(str prefix, str suffix) {
    text = utf16(prefix + suffix)
    return copy(text[1:4])
}
noinline inspect(utf16 text) {
    print(text, text.len(), text.count(utf16("𐐨")), sep="|")
}
noinline run(str prefix, str suffix) {
    let saved = cut(prefix,suffix)
    inspect(saved)
    let initial = utf16(prefix + suffix)
    mut growable(utf16) text = initial
    let view = copy(text[1:4])
    text += view
    inspect(view)
    print(text)
}
run("aé","𐐨b")
