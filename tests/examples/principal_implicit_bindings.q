// TARGETS: x86-64 aarch64 riscv64
// EXPECT: run: no alloc
run(int count) {
    int total = 0
    for i in 1..count { total += i }
    int total = total + 1
    return total
}
print(run(4))
