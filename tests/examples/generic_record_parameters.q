// TARGETS: x86-64 aarch64 riscv64
// EXPECT: unwrap: no alloc

generic U
struct Box { U item }

generic T
T unwrap(Box(T) box) { return box.item }

generic T
T first(Box(T) left, Box(T) right) { return left.item }

generic T
T relay(Box(T) box) { return unwrap(box) }

show(Box(int) count, Box(bool) ready) {
    print(relay(count), relay(ready), first(count, count))
}
show(Box(12), Box(true))
