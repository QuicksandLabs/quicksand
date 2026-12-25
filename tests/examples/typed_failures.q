// TARGETS: x86-64 aarch64 riscv64
// EXPECT: withdraw: no alloc
// EXPECT: settle: no alloc

struct Overdrawn {
    int balance
    int asked
}
struct Frozen { bool legal }
struct Tampered { int at }

noinline int err(Overdrawn | Frozen) panic(Tampered | IntegerOverflow) withdraw(int balance, int amount) {
    if amount < 0 { panic(Tampered(amount)) }
    if amount == 13 { return err(Frozen(true)) }
    if amount > balance { return err(Overdrawn(balance, amount)) }
    return balance - amount
}

noinline int err(Frozen) panic(Tampered | IntegerOverflow) settle(int balance, int amount) {
    match withdraw(balance, amount) {
        ok(left) => return left
        err(Overdrawn o) => return o.balance - o.asked
    }
}

report(int amount) {
    match settle(50, amount) {
        ok(left) => print("left", left)
        err(Frozen f) => print("frozen", f.legal)
        panic(Tampered t) => print("tampered", t.at)
    }
}

report(30)
report(70)
report(13)
report(-4)
