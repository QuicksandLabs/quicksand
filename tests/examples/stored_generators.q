// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

collatz(int start) {
    mut n = start
    while (n != 1) {
        perform Yield(n)
        if (n % 2 == 0) { n = floordiv(n, 2) } else { n = 3 * n + 1 }
    }
    perform Yield(1)
}

let steps = collatz(6)
mut shown = 0
for n in steps {
    print(n)
    shown += 1
    if (shown == 3) { break }
}
mut rest = 0
for n in steps { rest += 1 }
print(rest)
