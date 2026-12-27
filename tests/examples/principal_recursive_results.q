// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// Requires principal recursive seed
// CHECK x86-64: <total>
total(list(int) xs,int n) {
    if n > 0 { return xs[n-1] + total(xs,n-1) }
    return 0
}
build(list(int) xs,int n) {
    if n > 0 {
        mut tail = build(xs,n-1)
        tail.append(xs[n-1])
        return tail
    }
    let list(int) empty = []
    return empty
}
print(total([1,2,3],3),build([1,2,3],3))
