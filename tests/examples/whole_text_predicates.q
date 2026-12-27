// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc
// CHECK x86-64: <rt_affix_whole
noinline inspect(str text, str query) {
    print(text.startswith(query), text.count(query), query in text, text.index(query) ?? -1)
}
inspect("ababa", "ab")
inspect("", "ab")
