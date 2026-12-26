// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

dataclass Reading {
    int sensor
    int value
    bool fresh
}

class Hub {
    waiting = none
    int clock = 0
    handle {
        Sample(int sensor), k => {
            print("sample", sensor)
            waiting = k
        }
        Report(int value), k => {
            clock += 1
            waiting(Reading(clock, value, value >= 0))
            k()
        }
    }
}

average(int count) {
    mut total = 0
    mut used = 0
    for i in 1..count {
        Reading r = perform Sample(i)
        if r.fresh {
            total += r.value
            used += 1
        }
        print("reading", r.sensor, r.value, r.fresh)
    }
    print("average", floordiv(total, used))
}

apply (h = Hub()) {
    let t = start(average, 3)
    t()
    perform Report(40)
    perform Report(-1)
    perform Report(20)
}
