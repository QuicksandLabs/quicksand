// TARGETS: x86-64 aarch64 riscv64
// EXPECT: collect: no alloc

int? value(int i) {
    return i if i != 1 else none
}

collect(int end) {
    mut total = 0
    for (mut i = 0; i < end; i += 1) invariant 0 <= i <= end {
        let next = value(i) ?? continue
        total += next
    }
    return total
}

print(collect(4))
