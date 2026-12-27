// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <sample>
noinline sample(int n, int offset) {
    values = [n, n+offset]
    print(values)
    return values.sum()
}
run() {
    print(sample(3, 4))
}
run()
