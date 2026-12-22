// TARGETS: x86-64
// EXPECT: show: frame <= 512

show(list(int) samples, int start, int stop, int step) {
    print(samples[start:stop:step], samples[::-1])
}
show([10, 20, 30, 40, 50, 60], 1, 6, 2)
