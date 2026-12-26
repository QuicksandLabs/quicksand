// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Scheduler {
    ready = []
    int switches = 0
    handle {
        Spawn(task), k => {
            ready.append(task)
            k()
        }
        Yield(), k => {
            switches += 1
            ready.append(k)
        }
        Run(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k(switches)
        }
    }
}

job(int id, int rounds) {
    for i in 1..rounds {
        print(id * 10 + i)
        perform Yield()
    }
    print(id * 100)
}

parent() {
    print(1)
    perform Spawn(start(job, 5, 2))
    perform Yield()
    print(2)
}

apply (s = Scheduler()) {
    perform Spawn(start(job, 1, 2))
    perform Spawn(start(job, 2, 3))
    perform Spawn(start(parent))
    print(perform Run())
}
