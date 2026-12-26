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

readings(int sensor, int count) {
    for i in 1..count { perform Yield(sensor * 100 + i) }
}

scaled(int sensor, int count) {
    mut seen = 0
    for r in readings(sensor, count) {
        seen += 1
        perform Yield(r * 10 + seen)
    }
}

poll(int sensor) {
    mut total = 0
    for r in readings(sensor, 3) {
        print("sensor", sensor, "read", r)
        total += r
        perform Pause()
    }
    print("sensor", sensor, "total", total)
}

apply (s = Scheduler()) {
    spawn poll(1)
    spawn poll(2)
    perform Run()
}

let g = scaled(7, 3)
print(g.next() ?? -1)
for x in g { print(x) }
