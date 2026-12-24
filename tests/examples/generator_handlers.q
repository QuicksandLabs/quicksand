// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Tens {
    handle {
        Scale(v), k => k(v * 10)
    }
}
class Ones {
    handle {
        Scale(v), k => k(v + 1)
    }
}
walk(int n) {
    apply (t = Tens()) {
        for i in 1..n { perform Yield(perform Scale(i)) }
    }
    perform Yield(perform Scale(100))
}
apply (o = Ones()) {
    for x in walk(2) { print(x, perform Scale(x)) }
    let g = walk(1)
    for x in g { print("g", x, perform Scale(x)) }
}
