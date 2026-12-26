// TARGETS: x86-64 aarch64 riscv64
// EXPECT: parse: no alloc

parse(str number, str duration) {
    print(int.parse(number[1:-1]), int(ms).parse(duration))
}
parse("x123x", "25ms")
