// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

dataclass Interest {
    int fd
    bool writing
    int deadline
}

class EventLoop {
    parked = []
    list(int) fds = []
    handle {
        Wait(Interest want), k => {
            print("park", want.fd, want.writing, want.deadline)
            parked.append(k)
            fds.append(want.fd)
        }
        Ready(int fd), k => {
            mut i = 0
            while i < fds.len() {
                if fds[i] == fd {
                    print("wake", fd)
                    if i == 0 {
                        fds.pop(0)
                        parked.pop(0)(fd * 100)
                    } else {
                        fds.pop()
                        parked.pop()(fd * 100)
                    }
                    i = fds.len()
                }
                i += 1
            }
            k()
        }
    }
}

conn(int fd) {
    got = perform Wait(Interest(fd, false, fd + 50))
    print("read", fd, got)
    sent = perform Wait(Interest(fd, true, fd + 90))
    print("wrote", fd, sent)
}

apply (loop = EventLoop()) {
    a = start(conn, 4)
    a()
    b = start(conn, 9)
    b()
    perform Ready(9)
    perform Ready(4)
    perform Ready(4)
    perform Ready(9)
}
