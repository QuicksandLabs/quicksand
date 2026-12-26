// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Prompter {
    waiting = none
    handle {
        Confirm(int item), k => {
            print("confirm", item)
            waiting = k
        }
        Reply(bool yes), k => {
            waiting(yes)
            k()
        }
    }
}

remove(int item) {
    if perform Confirm(item) {
        print("removed", item)
    } else {
        print("kept", item)
    }
}

retry(int tries) {
    mut left = tries
    while left > 0 && !perform Confirm(left) { left -= 1 }
    print("stopped at", left)
}

apply (p = Prompter()) {
    a = start(remove, 7)
    a()
    perform Reply(true)
    b = start(remove, 8)
    b()
    perform Reply(false)
    c = start(retry, 3)
    c()
    perform Reply(false)
    perform Reply(true)
}
