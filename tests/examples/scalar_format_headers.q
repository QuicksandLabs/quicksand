// TARGETS: x86-64 aarch64 riscv64
// EXPECT: render: alloc
// CHECK x86-64: <rt_format_whole_integer>
noinline render(int64 n) { return str(n) }
show(int64 n, bool flag, double ratio) {
    print("[" + render(n) + "]",str(flag),str(ratio))
}
show(-42,true,1.25)
