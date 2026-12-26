// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Mailbox {
    reader = none
    int sent = 0
    handle {
        Receive(), k => { reader = k }
        Send(int x), k => {
            r = reader
            sent += 1
            r(x)
            k()
        }
    }
}

listener(int base) {
    total = base
    while total < 100 {
        got = perform Receive()
        total += got
        print(total)
    }
}

apply (m = Mailbox()) {
    c = start(listener, 5)
    c()
    perform Send(10)
    perform Send(30)
    perform Send(70)
    perform Send(1)
}
