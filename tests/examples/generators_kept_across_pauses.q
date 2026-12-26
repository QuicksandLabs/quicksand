// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Scheduler {
    ready = []
    handle {
        Spawn(t), k => {
            ready.append(t)
            k()
        }
        Pause(), k => { ready.append(k) }
        Run(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k()
        }
    }
}

ticks(int n) {
    for i in 1..n { perform Yield(i * 10) }
}

pairs(int n) {
    let a = ticks(n)
    let b = ticks(n)
    _ = b.next()
    for x in a { perform Yield(x + floordiv(b.next() ?? 0, 10)) }
}

worker(int id) {
    let clock = ticks(3)
    print(id, "first", clock.next() ?? -1)
    perform Pause()
    for t in clock {
        print(id, "tick", t)
        perform Pause()
    }
    print(id, "after", clock.next() ?? -1)
}

apply (s = Scheduler()) {
    spawn worker(1)
    spawn worker(2)
    perform Run()
}

let p = pairs(3)
for v in p { print(v) }
