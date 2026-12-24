// TARGETS: x86-64 aarch64 riscv64
// EXPECT: fallback: no alloc
fallback() { print("fallback"); return 3 }
pick(..kw opts) { return opts.value ?? fallback() }
choose(int default_value, ..kw opts) { return opts.first ?? (opts.second ?? default_value) }
run() {
    print(pick(value="given"), pick())
    print(choose(9), choose(9,second=false), choose(9,first="first"))
}
run()
