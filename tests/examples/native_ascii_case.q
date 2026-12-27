// TARGETS: x86-64 aarch64 riscv64
// EXPECT: shout: alloc
noinline shout(str text) { return text.upper() + "!" }
noinline calm(ascii text) { return text.lower() }
let greeting = "Hello, " + "World"
print(shout(greeting), calm(ascii(greeting)), greeting.reversed())
