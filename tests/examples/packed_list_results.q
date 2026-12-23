// TARGETS: x86-64
// CHECK: <rt_move_unique_packed>
// CHECK: <rt_clone_unique_packed>
noinline make(int n) { return [n,n+1,n+2] }
noinline relay(int n) { return make(n) }
run(int n) {
    values = relay(n)
    saved = copy(values)
    values.append(9)
    print(values, saved)
}
run(3)
