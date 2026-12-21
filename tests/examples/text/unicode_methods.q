// TARGETS: x86-64
// EXPECT: main: alloc

utf16 text = "\u{a0}Café\u{2028}déjà\u{2003}"
trimmed = text.strip()
print(trimmed.upper().lines())
print(trimmed.lower().lines().len())
