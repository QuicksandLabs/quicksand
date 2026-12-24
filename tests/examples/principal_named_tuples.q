// TARGETS: x86-64 aarch64 riscv64
// EXPECT: options: no alloc
options(int n) { return (step=n, value=2) }
combine(int value, int step=9) { return value*10+step }
forward(options) { return combine(...options, value=7) }
run(int n) {
    let pair=options(n)
    let step, value=pair
    return pair.step, step, value, forward(pair), combine(...options(n), value=8)
}
print(run(3))
