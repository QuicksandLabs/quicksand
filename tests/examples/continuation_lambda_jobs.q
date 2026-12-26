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

retry(step, int tries) {
    for i in 1..tries {
        spawn step(i)
        perform Pause()
    }
}

apply (s = Sched()) {
    greet = (int n) {
        print("hello", n)
        perform Pause()
        print("bye", n)
    }
    spawn greet(1)
    spawn retry((int attempt) {
        perform Pause()
        print("attempt", attempt)
    }, 2)
    perform Run()
}
