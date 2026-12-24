// TARGETS: x86-64 aarch64 riscv64
// EXPECT: next_count: no alloc

int? lookup(bool present, int value) {
    return value if present else none
}

next_count(int remaining, int total) {
    if remaining == 0 { return total }
    become next_count(remaining - 1, total + 1)
}

checked_count(bool present) {
    precheck (initial = lookup(present, 4)) {
        return next_count(20, initial)
    }
}

print(checked_count(true))
match checked_count(false) { panic(reason) => print(reason) }
