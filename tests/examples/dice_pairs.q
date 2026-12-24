// TARGETS: x86-64 aarch64 riscv64
// EXPECT: lucky: no alloc

lucky(int sides, int target) {
    let rolls = ((a, b) for a in 1..sides for b in a..sides if a + b == target)
    print("first", rolls.next() ?? (0, 0))
    for roll in rolls {
        print("also", roll)
    }
}

lucky(6, 7)
