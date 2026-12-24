// TARGETS: x86-64 aarch64 riscv64
// EXPECT: sample: no bounds check
sample(int n) {
    int values[4] = [2,4,6,8]
    values[1] = n
    return values[1],sizeof values,values.len()
}
print(sample(17))
