// TARGETS: x86-64 aarch64 riscv64
// EXPECT: check: no alloc

check(int mode) heap(0) {
    text = "alpha"
    if mode < 0 { text = "beta" }
    saved = text
    print(saved < "beta", saved.startswith("a"), saved.endswith("a"))
}
check(1)
check(-1)
