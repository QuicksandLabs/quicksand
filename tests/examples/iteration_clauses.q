// TARGETS: x86-64 aarch64 riscv64
// EXPECT: total: no alloc

build_pairs(list(int) counts) {
    return [x * y for x in counts if x > 0 for y in 1..x if y < x]
}
total(list(int) counts) {
    return sum(x * y for x in counts if x > 0 for y in 1..x if y < x)
}
mapping(list(int) counts) {
    return {x * 10 + y: y for x in counts if x > 0 for y in 1..x}
}
print(build_pairs([0, 1, 3]), total([0, 1, 3]), mapping([0, 1, 3])[32])
print(build_pairs([]), total([]))
