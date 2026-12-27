// TARGETS: x86-64 aarch64 riscv64
// EXPECT: checked_sum: no alloc

checked_sum(list(int8) samples) {
    return sum(x for x in samples if x > 0)
}
wrapping_sum(list(wrap int8) samples) {
    return sum(x for x in samples)
}
floating_sum(list(double) samples) {
    return sum(x for x in samples)
}
print(checked_sum([12, -3, 4]), checked_sum([]))
match checked_sum([100, 100]) {
    ok(v) => print(v)
    panic(IntegerOverflow _) => print("overflow")
}
print(wrapping_sum([100, 100]), floating_sum([1.5, 2.5]) == 4.0)
