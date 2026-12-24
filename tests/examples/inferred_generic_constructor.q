// TARGETS: x86-64 aarch64 riscv64
// EXPECT: make: no alloc

generic T
struct Box { T item; int serial }
make(x, int serial) { return Box(item = x, serial = serial) }
generic T
T unwrap(Box(T) box) { return box.item }
result(int n, bool flag) {
    print(unwrap(make(n, 1)), unwrap(make(flag, 2)), make(n, 3).serial)
}
result(12, true)
