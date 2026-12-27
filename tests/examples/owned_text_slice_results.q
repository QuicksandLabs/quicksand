// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_unique_clone_native_text>
noinline cut(str a, str b, int hi) {
    text = a+b
    return copy(text[1:hi])
}
noinline relay(str a, str b, int hi) { return cut(a,b,hi) }
noinline inspect(str text) { print(text,text.len()) }
run(int n) {
    result = relay("abc","def",n)
    inspect(result)
    print(result)
}
run(5)
