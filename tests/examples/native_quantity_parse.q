// TARGETS: x86-64
// EXPECT: parse: no alloc
noinline parse(str text) { return int(ms).parse(text) }
print(parse("+250ms"),parse("-1ms"),parse("2x5x0xmxsx"[::2]))
match parse("25s") { err(e)=>print(e) }
