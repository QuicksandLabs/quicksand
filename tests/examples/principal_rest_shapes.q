// TARGETS: x86-64 aarch64 riscv64
// EXPECT: read: no alloc
pack(...args) { return args }
relay(...args) { return pack(...args) }
read(..kw opts) { return opts.value }
forward(..kw opts) { return read(...opts) }
mixed(...args, ..kw opts) { return args, opts }
run(x) {
    pair = relay(x, "text")
    result = forward(value=x)
    both = mixed(x, 7, enabled=true)
    print(pair, result, both)
}
run(5)
