// TARGETS: x86-64 aarch64 riscv64
// CHECK x86-64: <unit_at>
// EXPECT: unit_at: no alloc
noinline byte_at(str text, int index) { return text[index] }
noinline unit_at(utf16 text, int index) { return text[index] }
noinline last(utf16 text) { return text[-1] }
noinline inspect(str text) {
    let wide = utf16(text)
    let view = wide[1:]
    print(byte_at(text,1), unit_at(view,0), last(view))
    match unit_at(view,view.len()) {
        panic(e) => print(e)
        ok(v) => print(v)
    }
}
inspect("hé𐐨")
