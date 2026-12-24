// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inspect: no alloc
inspect(int n) {
    int values[4] = [n,4,4,8]
    return values.sum(),values.min() ?? 0,values.max() ?? 0,values.count(4),values.index(n) ?? -1
}
print(inspect(3),inspect(9))
