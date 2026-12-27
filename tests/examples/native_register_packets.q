// TARGETS: x86-64 aarch64 riscv64
// EXPECT: read_fixed: no alloc, no bounds check
noinline read_fixed(int xs[4]) { return xs[1]+xs[3] }
noinline left(int n, int xs[4]) { return n+xs[0] }
noinline right(int xs[4], int n) { return xs[3]-n }
noinline both(int xs[4], int ys[4]) { return xs[0]+ys[3] }
noinline scalar_pair(int a, int b) { int values[2]=[a,b]; return values.sum() }
noinline span(list(int) xs) { return xs[0] }
work(int n) {
    int xs[4]=[n,2,3,4]
    int ys[4]=[n,2,3,4]
    return read_fixed(xs),left(n+1,xs),right(ys,n+2),both(xs,ys),scalar_pair(n,n+1)
}
print(work(7))
xs = [2,3,4,5,6,7,8]
print(span(xs[4:]),span(xs[:3]))
match span(xs[:0]) { panic(e) => print(e) ok(v) => print(v) }
print(span(xs[-2:]))
