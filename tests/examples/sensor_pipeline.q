// TARGETS: x86-64 aarch64 riscv64
// EXPECT: alerts: no alloc

alerts(list(int) readings, int limit) {
    let scaled = (r * 10 for r in readings)
    let high = (s for s in scaled if s > limit)
    print("first alert", high.next() ?? 0)
    for value in high {
        print("alert", value)
    }
}

alerts([3, 9, 4, 12, 7], 60)
