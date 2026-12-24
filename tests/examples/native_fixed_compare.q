// TARGETS: x86-64 aarch64 riscv64
// EXPECT: before: no alloc
noinline before(int a[3],int b[3]) {
    return a!=b
}
sample(int n) {
    int a[3]=[n,2,3]
    int b[3]=[1,2,4]
    return before(a,b),a==b
}
print(sample(1),sample(2))
