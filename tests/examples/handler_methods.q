// TARGETS: x86-64 aarch64 riscv64
// EXPECT: work: no alloc

class Queue {
    int pending
    int done
    int served
    take() {
        pending -= 1
        served += 1
        return served
    }
    drain() {
        while pending > 0 { take() }
        done += 1
        return done
    }
    handle {
        Push(n), k => { pending += n; k(served) }
        Flush(), k => k(drain())
    }
}

work() {
    a = perform Push(3)
    b = perform Flush()
    c = perform Push(2)
    d = perform Flush()
    return a * 1000 + b * 100 + c * 10 + d
}

apply (q = Queue(0, 0, 0)) { print(work()) }
