// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inspect: no alloc
make(int offset) { return (int x, y=offset+x) { return x+y } }
inspect(int offset) {
    let next = (int x, step=offset) { return x+step }
    let identity = (x) { return x }
    return next(3),next(3,step=7),identity(1),identity(true),make(offset)(2)
}
counter(int n) {
    mut value = n
    let advance = () { value += 1; return value }
    return advance(),advance()
}
print(inspect(4),counter(5))
