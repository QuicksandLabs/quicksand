// TARGETS: x86-64 aarch64 riscv64
// EXPECT: show: no alloc

show(list(int) xs, int i) {
    print("row", xs[i], "", sep="|", end="")
    print("done")
}
show([7],0)
