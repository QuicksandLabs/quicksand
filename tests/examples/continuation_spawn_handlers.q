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

class Console { handle { Log(int n), k => { print("console", n); k() } } }
class Audit { handle { Log(int n), k => { print("audit", n); k() } } }

step(int id) {
    perform Log(id)
    perform Pause()
    perform Log(id * 10)
}

apply (s = Scheduler()) {
    apply (c = Console()) {
        spawn step(1)
        apply (a = Audit()) { spawn step(2) }
        spawn step(3)
        perform Run()
        apply (a = Audit()) { spawn step(4) }
        spawn step(5)
        perform Run()
    }
}
