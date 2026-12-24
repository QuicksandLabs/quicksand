// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

fib(int count) {
    mut a = 0
    mut b = 1
    for i in 1..count {
        perform Yield(a)
        let next = a + b
        a = b
        b = next
    }
}

skip(int n) {
    let g = fib(n + 5)
    mut skipped = 0
    for i in 1..n { skipped += g.next() ?? 0 }
    print(skipped)
    return g
}

let rest = skip(3)
print(rest.next() ?? -1)
mut total = 0
for x in rest { total += x }
print(total)
print(rest.next() ?? -1)
