// TARGETS: x86-64 aarch64 riscv64
// EXPECT: around: no alloc

dataclass Acc { int total }
feed(Acc* a, int n) {
    for i in 0..n {
        a->total += i
        perform Yield(a->total)
    }
}
around(Acc* a) {
    return feed(a, 2)
}
show(g) {
    for x in g { print("show", x) }
}
mut acc = Acc(0)
let g = feed(&acc, 3)
for x in g { print(x) }
print(acc.total)
mut other = Acc(10)
mut h = around(&other)
print(h.next() ?? -1)
other.total = 100
show(h)
print(other.total)
