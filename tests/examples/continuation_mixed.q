// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Scheduler {
    ready = []
    handle {
        Spawn(task), k => {
            ready.append(task)
            k()
        }
        Yield(), k => { ready.append(k) }
        Run(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k()
        }
    }
}

class Pull {
    source = none
    int item = 0
    bool ready = false
    handle {
        Begin(task), k => {
            source = task
            k()
        }
        Emit(int x), k => {
            item = x
            ready = true
            source = k
        }
        Next(), k => {
            ready = false
            s = source
            s()
            k(ready)
        }
        Current(), k => k(item)
    }
}

squares(int n) {
    for i in 1..n { perform Emit(i * i) }
}

consumer(int id) {
    while perform Next() {
        x = perform Current()
        print(id * 100 + x)
        perform Yield()
    }
}

apply (p = Pull()) {
    perform Begin(start(squares, 5))
    apply (s = Scheduler()) {
        perform Spawn(start(consumer, 1))
        perform Spawn(start(consumer, 2))
        perform Run()
    }
}
