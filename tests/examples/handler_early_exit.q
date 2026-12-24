// TARGETS: x86-64 aarch64 riscv64
// EXPECT: Stop.Check: no alloc

class Stop {
    handle {
        Halt(code), k => { print("halt", code) }
        Check(v), k => {
            if (v > 3) { return }
            k(v * 2)
        }
    }
}
step(int i) {
    let doubled = perform Check(i)
    print("step", i, doubled)
    if (i == 2) { return }
    print("after", i)
}
quit(int code) {
    print("quitting")
    perform Halt(code)
}
apply (stop = Stop()) {
    for i in 1..9 { step(i) }
    print("unreached")
}
apply (stop = Stop()) {
    step(1)
    quit(5)
    print("unreached")
}
print("end")
