// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

dataclass Pt {
    int x
    int y
}
class Sched {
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
mover(p, steps, loud) {
    mut q = p
    for i in 1..steps {
        q = Pt(q.x + 1, q.y * 2)
        if loud { print("moved", q.x, q.y) }
        perform Pause()
    }
    print("done", q.x, q.y)
}
boss(n) {
    spawn mover(Pt(n, n), 2, true)
    perform Pause()
    print("boss", n)
}
apply (s = Sched()) {
    spawn mover(Pt(1, 1), 3, false)
    spawn boss(10)
    perform Run()
}
