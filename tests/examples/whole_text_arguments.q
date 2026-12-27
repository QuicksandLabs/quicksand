// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_parse_whole_int>
noinline count_text(str text) { return text.len() }
noinline parse_text(str text) { return int.parse(text) }
run(int n) {
    text = "1" + str(n)
    print(count_text(text), parse_text(text), count_text("abc"))
}
run(23)
