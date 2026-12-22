// TARGETS: x86-64
// CHECK: <sample>
noinline sample(int n, int offset) {
    values = [n, n+offset]
    print(values)
    return values.sum()
}
run() {
    print(sample(3, 4))
}
run()
