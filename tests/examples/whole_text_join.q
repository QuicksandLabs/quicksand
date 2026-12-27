// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_unique_join_whole>
noinline render(str first, str middle, str last) {
    text = first + middle + last
    saved = copy(text)
    text += ":" + first
    print(text, saved, sep="|")
}
render("alpha", "-", "beta")
