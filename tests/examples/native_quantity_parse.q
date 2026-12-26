// TARGETS: x86-64 aarch64 riscv64
// EXPECT: parse: no alloc
noinline parse(str text) { return int(ms).parse(text) }
print(parse("+250ms"),parse("-1ms"),parse("x250msx"[1:-1]))
match parse("25s") { err(e)=>print(e) }
