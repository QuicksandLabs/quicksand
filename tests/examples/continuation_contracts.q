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

int panic settle(int amount) requires amount > 0 ensures result >= amount {
    perform Pause()
    return amount + floordiv(amount, 10)
}

transfer(int id, int amount) requires id >= 0 && amount < 1000 {
    print("transfer", id, "queued", amount)
    perform Pause()
    print("transfer", id, "settled", settle(amount))
}

apply (s = Scheduler()) {
    spawn transfer(1, 250)
    spawn transfer(2, 40)
    perform Run()
}
