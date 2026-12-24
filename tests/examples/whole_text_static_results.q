// TARGETS: x86-64 aarch64 riscv64
// CHECK: <choose>
noinline choose(bool first) {
    if first { return "alpha" }
    return "beta"
}
noinline relay(bool first) { return choose(first) }
print(relay(true), relay(false))
