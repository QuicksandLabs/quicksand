// TARGETS: x86-64 aarch64 riscv64
// EXPECT: scan: no alloc
inline inspect(int xs[3], int at) { return xs[at]+xs.sum() }
scan(int n) {
    mut int64 total=0
    for i in 1..n {
        let int xs[3]=[i,2,3]
        let saved=xs
        total += inspect(xs,0)+saved[1]
    }
    return total
}
print(scan(4))
