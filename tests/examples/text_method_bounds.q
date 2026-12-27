// TARGETS: x86-64 aarch64 riscv64
// EXPECT: matches: no alloc

matches(utf16 text, utf16 begin, utf16 end) {
    return text.startswith(begin) && text.endswith(end)
}
normalize(utf16 text, utf16 trim) {
    return text.strip(trim).upper().lower()
}
denied(utf16 text, utf16 trim) heap(0) { return normalize(text, trim) }
let utf16 value = "éß𐐨é"
let utf16 decoration = "é"
let utf16 suffix = "𐐨é"
print(matches(value, decoration, suffix), normalize(value, decoration), value)
match denied(value, decoration) {
    ok(v) => print(v)
    err(OutOfMemory _) => print("no memory", value)
}
