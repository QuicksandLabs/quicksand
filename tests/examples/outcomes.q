// TARGETS: x86-64 aarch64 riscv64
// EXPECT: divide: no alloc, no division check
// EXPECT: report: no alloc, effects(io.write)
int? err panic divide(int n, int divisor) {
    if divisor == 0 {
        return err("empty divisor")
    }
    if n == 0 {
        return none
    }
    return floordiv(n, divisor)
}

report(n, divisor) {
    match divide(n, divisor) {
        ok(value) => print(value)
        none => print("absent")
        err(reason) => print(reason)
        panic(reason) => print(reason)
    }
}

report(29, 4)
report(0, 1)
report(1, 0)
report(-2147483648, -1)
report(7, -2)
