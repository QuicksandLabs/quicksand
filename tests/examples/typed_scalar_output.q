// TARGETS: x86-64 aarch64 riscv64
// EXPECT: show: frame <= 304

show(list(int) values, int n) {
    x = values[n]
    print(x, x < 0, x / 2.0, (uint64)42)
}
show([3,-7,11],1)
