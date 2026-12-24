// TARGETS: x86-64 aarch64 riscv64
// EXPECT: literal: no alloc
// EXPECT: choose: frame <= 224
noinline literal(int n) { if n < 0 { panic("static") }; return n }
noinline choose(int n) {
    message = "negative" if n < 0 else "positive"
    if n != 0 { err(message) }
    return n
}
match literal(-1) { panic(e) => print(e) }
match choose(1) { err(e) => print(e) }
