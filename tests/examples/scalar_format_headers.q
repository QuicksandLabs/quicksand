// TARGETS: x86-64
// CHECK: <rt_format_whole_integer>
noinline render(int64 n) { return str(n) }
show(int64 n, bool flag, double ratio) {
    print("[" + render(n) + "]",str(flag),str(ratio))
}
show(-42,true,1.25)
