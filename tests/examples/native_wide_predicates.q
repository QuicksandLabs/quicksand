// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inspect: no alloc

noinline inspect(utf16 text, utf16 query) {
    print(text.startswith(query), text.endswith(query), text.count(query),
          query in text, text.index(query) ?? -1)
}
noinline choose(bool second) {
    if second { return utf16("東京東京") }
    return utf16("é𐐨é")
}
inspect(choose(false), utf16("é"))
inspect(choose(true), utf16("東京"))
