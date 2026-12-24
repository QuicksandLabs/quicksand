// TARGETS: x86-64 aarch64 riscv64
// EXPECT: make: no alloc

dataclass Point { int x; int y }
walk(int n) {
    mut total = 0
    for i in 0..n {
        total += i
        perform Yield(Point(i, total))
    }
}
let g = walk(3)
for p in g { print(p.x, p.y) }
mut h = walk(2)
let first = h.next() ?? Point(-1, -1)
print(first.x, first.y)
for p in h { print("rest", p.x, p.y) }
make(int n) { return walk(n) }
for p in make(1) { print("m", p.x + p.y) }
