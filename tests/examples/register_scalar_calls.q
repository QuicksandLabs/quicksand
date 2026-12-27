// TARGETS: x86-64 aarch64 riscv64
// EXPECT: show: frame <= 288
// EXPECT: sum6: frame <= 184

sum6(wrap int a, wrap int b, wrap int c, wrap int d, wrap int e, wrap int f) {
    return a+b+c+d+e+f
}
show(list(int) items) {
    print(items, sum6(1,2,3,4,5,6))
}
show([1,2])
