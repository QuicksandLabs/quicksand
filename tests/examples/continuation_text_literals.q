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

greet(int x) {
    hello = "hello from"
    perform Pause()
    print(hello, x)
    return x + 1
}

job(int x) {
    tag = "job"
    for i in 0..2 {
        step = "step"
        perform Pause()
        print(tag, x, step, i)
    }
    y = greet(x)
    print(tag, x, "done", y)
}

labels(int n) {
    prefix = "item"
    for i in 0..n {
        perform Yield(i)
        print(prefix, i)
    }
}

apply (s = Sched()) {
    spawn job(1)
    spawn job(2)
    perform Run()
}
for v in labels(2) { print("got", v) }
