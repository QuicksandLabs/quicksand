// TARGETS: x86-64 aarch64 riscv64
// EXPECT: total: no alloc

lowest(list(int8) samples) { return samples.min() }
highest(list(int8) samples) { return samples.max() }
total(list(int8) samples) { return samples.sum() }
wrapping(list(wrap int8) samples) { return samples.sum() }
render(list(int8) samples) {
    print(lowest(samples) ?? -1, highest(samples) ?? -1)
}
render([2, -5, 4])
render([])
match total([100, 100]) {
    ok(v) => print(v)
    panic(IntegerOverflow _) => print("overflow")
}
print(wrapping([100, 100]), total([]))
