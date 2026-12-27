// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_move_unique_packed>
noinline make(int n) { return [n,n+1,n+2] }
noinline relay(int n) { return make(n) }
run(int n) {
    values = relay(n)
    saved = copy(values)
    values.append(9)
    print(values, saved)
}
run(3)
