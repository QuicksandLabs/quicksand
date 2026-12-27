// TARGETS: x86-64 aarch64 riscv64
// EXPECT: find_value: no alloc

find_value(list(int8) values, int8 needle) {
    return values.index(needle) ?? -1
}
find_text(str source, str needle) {
    return source.index(needle) ?? -1
}
let list(int8) values = [2, 4, 4]
let str source = "abab"
print(values.count(4), find_value(values, 4), find_value(values, 7))
print(source.count("ab"), find_text(source, "ab"), find_text(source, "x"))
