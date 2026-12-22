// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inside: no alloc, effects(none)

inside(int low, int value, int high) {
    return low <= value < high
}

print(inside(2, 2, 5), inside(2, 5, 5), inside(2, 1, 5))
