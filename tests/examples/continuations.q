// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Turns {
    first = none
    second = none
    int pauses = 0
    queue(k) {
        if first == none { first = k } else { second = k }
    }
    handle {
        Pause(int weight), k => {
            pauses += weight
            queue(k)
        }
        Run(), k => {
            while first != none {
                next = first
                first = second
                next()
            }
            k(pauses)
        }
    }
}

worker(int id, int rounds) {
    for i in 1..rounds {
        print(id * 10 + i)
        perform Pause(id)
    }
    print(id * 100)
}

apply (turns = Turns()) {
    a = start(worker, 1, 3)
    b = start(worker, 2, 2)
    a()
    b()
    a()
    print(perform Run())
}
