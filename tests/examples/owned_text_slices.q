// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_view_text_span>
noinline show(str text) { print(text,text.len(),text.count("b")) }
noinline join(str a, str b) { return a + b }
run(str left, str right) {
    text = join(left,right)
    first = text[1:4]
    second = first[1:]
    print(first,second)
    show(second)
    text += "!"
    print(text)
}
run("abc","abc")
