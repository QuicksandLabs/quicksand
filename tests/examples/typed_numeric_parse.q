// TARGETS: x86-64
// EXPECT: parse: no alloc

parse(str number, str duration) {
    print(int.parse(number[::-1]), int(ms).parse(duration))
}
parse("321", "25ms")
