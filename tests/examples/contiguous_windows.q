// TARGETS: x86-64 aarch64 riscv64
// EXPECT: show: frame <= 512

show(list(int) samples, int start, int stop) {
    print(samples[start:stop], samples[-3:])
}
show([10, 20, 30, 40, 50, 60], 1, 6)
