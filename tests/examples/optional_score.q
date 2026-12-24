// TARGETS: x86-64 aarch64 riscv64
// EXPECT: score: no alloc

bool? err(str) available(int mode) {
    if mode == 0 { return none }
    if mode == 1 { return err("original") }
    return true
}

int err(str) score(int mode) {
    let present = available(mode) ?? return 99
    return 7 if present else 0
}

print(score(0), score(2))
match score(1) { ok(x) => print(x), err(e) => print(e) }
