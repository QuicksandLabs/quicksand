// TARGETS: x86-64 aarch64 riscv64
// EXPECT: candidate: no alloc

candidate(int count, bool valid) {
    return count > 2 && valid || count == 0
}

print(candidate(5, true), candidate(5, false), candidate(0, false))
