// TARGETS: x86-64 aarch64 riscv64
// EXPECT: bounds: no alloc
(int lo, int hi) bounds(int n) {
    lo=0
    if n > 0 { hi=n; return }
    hi=lo
}
(int x, int y) swapped(int n) {
    x,y=n,0
    x,y=y,x
}
print(bounds(5),bounds(-1),swapped(7))
