// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Cursor {
    parked = none
    int seen = 0
    handle {
        Visit(int key), k => {
            seen = key
            parked = k
        }
        Advance(), k => {
            key = seen
            parked()
            k(key)
        }
    }
}

walk(int lo, int hi) recursion(5) {
    if lo > hi { return }
    mid = floordiv(lo + hi, 2)
    walk(lo, mid - 1)
    perform Visit(mid * mid)
    walk(mid + 1, hi)
}

int panic depth_sum(int n) recursion(6) {
    if n == 0 { return 0 }
    perform Visit(n)
    below = depth_sum(n - 1)
    return n + below
}

tree() {
    walk(1, 12)
    print("tree finished")
}

chain() { print("chain total", depth_sum(5)) }

apply (c = Cursor()) {
    let t = start(tree)
    t()
    mut total = 0
    for i in 1..12 { total += perform Advance() }
    print("squares", total)
    let u = start(chain)
    u()
    for i in 1..5 { perform Advance() }
}
