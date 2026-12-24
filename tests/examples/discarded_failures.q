// TARGETS: x86-64 aarch64 riscv64
// EXPECT: increment: frame <= 240

increment(int n) { return n + 1 }
match increment(2147483647) { panic(IntegerOverflow _) => print("limit") }
print(increment(9))
