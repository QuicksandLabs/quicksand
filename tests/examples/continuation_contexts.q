// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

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
class Plain { handle { Say(int n), k => { print("plain", n); k() } } }
class Fancy { handle { Say(int n), k => { print("fancy", n); k() } } }
job(int n) {
    perform Say(n)
    perform Pause()
    perform Say(n + 100)
}
run_two(int base) {
    apply (s = Sched()) {
        spawn job(base)
        spawn job(base + 1)
        perform Run()
    }
}
apply (p = Plain()) { run_two(1) }
apply (f = Fancy()) { run_two(10) }
apply (p = Plain()) { run_two(20) }
