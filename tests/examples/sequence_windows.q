// TARGETS: x86-64 aarch64 riscv64
// EXPECT: middle: no alloc

middle(str text, int start, int stop) {
    return text[start:stop]
}

letter(utf16 text, int start) {
    return text[start:][0]
}

utf16 label = "aéz"
print(middle("abcdef", 1, 4), letter(label, 1))
