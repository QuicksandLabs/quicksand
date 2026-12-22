// TARGETS: x86-64
// CHECK: <rt_validate_span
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
