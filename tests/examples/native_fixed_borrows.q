// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inspect: no alloc, no bounds check
noinline inspect(int values[4]) {
    return values[0]+values.sum()+values.count(values[2])
}
sample(int n) {
    int values[4] = [n,2,3,4]
    total = inspect(values)
    values[1] = n
    return total,values[1]
}
print(sample(9))
