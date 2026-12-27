// TARGETS: x86-64 aarch64 riscv64
// EXPECT: price: no alloc

price(int age) {
    if age in 0..4 { return 0 }
    if age in 5..17 { return 8 }
    if age in 65..120 { return 10 }
    return 15
}

for age in [3, 12, 40, 70] {
    print(age, price(age))
}
