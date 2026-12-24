// TARGETS: x86-64 aarch64 riscv64
// EXPECT: relay: no alloc
relay(...args, ..kw opts) { print(...args, ...opts) }
run() {
    relay("hi", 2, sep="-")
    relay()
    print(...(1,2), ...(sep="-",end="!"), sep="+")
}
run()
