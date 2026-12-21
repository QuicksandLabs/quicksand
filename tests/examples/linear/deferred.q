// TARGETS: x86-64
// EXPECT: close: effects(io.write), no alloc
linear(close) struct Lease {
    int id
}

close(Lease lease) {
    id = destruct lease
    print("returned", id)
}

finish_later(Lease lease) {
    return () { close(lease) }
}

run(fn() -> void err step) {
    step()
}

let first = Lease(1)
let done = () { close(first) }
done()
let second = finish_later(Lease(2))
second()
let third = Lease(3)
run(() { close(third) })
