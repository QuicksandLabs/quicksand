// TARGETS: x86-64
// CHECK: <rt_unique_case_native16>
noinline convert(str prefix, str suffix) {
    text = prefix + suffix
    wide = utf16(text)
    narrow = utf8(wide)
    print(narrow.upper(), wide[1:].lower(), text.upper(), sep="|")
}
convert("xΟΣß", "𐐨")
