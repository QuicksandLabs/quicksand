// TARGETS: x86-64 aarch64 riscv64
// EXPECT: Stop.Check: no alloc

class Stop {
    handle {
        Check(v), k => {
            if (v > 2) {
                print("stop", v)
                return
            }
            k(v * 10)
        }
    }
}
walk(int n) {
    for i in 1..n { perform Yield(perform Check(i)) }
}
apply (s = Stop()) {
    let g = walk(5)
    for x in g { print(x) }
    print("not reached")
}
print("after one")
apply (s = Stop()) {
    mut h = walk(9)
    print(h.next() ?? -1)
    print(h.next() ?? -1)
    print(h.next() ?? -1)
    print("not reached")
}
print("after two")
apply (s = Stop()) {
    let g = walk(2)
    for x in g { print("ok", x) }
    print("reached")
}
