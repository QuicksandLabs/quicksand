// TARGETS: x86-64 aarch64 riscv64
// EXPECT: present: alloc
// CHECK x86-64: <rt_validate_span
noinline present(str input) {
    checked = utf8(input)
    print(checked.upper(), checked.len(), sep="|")
}
noinline sample(str a, str b) {
    text = a+b
    present(text)
    print(utf8(text[1:]))
}
sample("xhé","𐐨")
