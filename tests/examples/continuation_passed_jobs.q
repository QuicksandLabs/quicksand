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

pack(Order o) {
    print("packing", o.id)
    perform Pause()
    print("packed", o.id, o.items)
}

ship(Order o) {
    perform Pause()
    print("shipped", o.id)
}

launch(step, o) {
    spawn step(o)
}

both(first, second, o) {
    launch(first, o)
    launch(second, o)
}

apply (s = Sched()) {
    both(pack, ship, Order(1, 3))
    launch(pack, Order(2, 5))
    perform Run()
}
