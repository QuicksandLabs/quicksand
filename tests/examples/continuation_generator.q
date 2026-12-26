// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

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

apply (p = Pull()) {
    perform Begin(start(squares, 4))
    total = 0
    while perform Next() {
        x = perform Current()
        print(x)
        total += x
    }
    print(total)
}
