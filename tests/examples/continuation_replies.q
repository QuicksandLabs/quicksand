// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

dataclass Reply {
    int status
    int bytes
    bool cached
}

class Network {
    waiting = none
    handle {
        Request(int path), k => {
            print("request", path)
            waiting = k
        }
        Respond(int size), k => {
            waiting(size)
            k()
        }
    }
}

fetch(int path) {
    size = perform Request(path)
    if size < 0 { return Reply(404, 0, false) }
    return Reply(200, size, size > 1000)
}

page(int path) {
    first = fetch(path)
    print(first.status, first.bytes, first.cached)
    second = fetch(path + 1)
    print(second.status, second.bytes, second.cached)
}

apply (net = Network()) {
    p = start(page, 10)
    p()
    perform Respond(2048)
    perform Respond(-1)
}
