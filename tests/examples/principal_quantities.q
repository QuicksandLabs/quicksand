// TARGETS: x86-64 aarch64 riscv64
// EXPECT: scale: no alloc
unit ticks
unit batch = 4 ticks
combine(a,b) { return a+b,a-b,floordiv(a,b) }
scale(value) { return (value+500ms).to(s,floor) }
print(combine(9ticks,2batch),scale(1750ms),scale(-1750ms),int(ms).parse("250ms"))
