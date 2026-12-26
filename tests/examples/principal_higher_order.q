// TARGETS: x86-64 aarch64 riscv64
// EXPECT: use: no alloc
use(f) {
    return f(2)+1, 0 if f(true) else 1
}
apply_one(f,x) {
    return f(x)
}
make(int offset) {
    return (int x, step=offset+x) { return x+step }
}
run(int offset) {
    let identity = (x) { return x }
    return use(identity),apply_one(make(offset),3)
}
print(run(7))
