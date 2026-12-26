// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

dataclass Order {
    int id
    int items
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

repeat(step, int times) {
    for i in 1..times {
        spawn step(i)
        perform Pause()
    }
}

schedule(Order order, int fee) {
    total = order.items * fee
    spawn repeat((int attempt) {
        perform Pause()
        print("order", order.id, "attempt", attempt, "total", total)
    }, 2)
}

apply (s = Sched()) {
    schedule(Order(7, 3), 5)
    schedule(Order(8, 1), 9)
    perform Run()
}
