// TARGETS: x86-64 aarch64 riscv64
// EXPECT: nested: no alloc
generic U
struct Box { U item }
generic T
T nested(Box(Box(T)) box) { return box.item.item }
generic T
Box(T) keep_box(Box(T) box) { return box }
show(Box(Box(int)) count, Box(Box(bool)) ready) {
    print(nested(count), nested(ready), keep_box(count).item.item)
}
show(Box(Box(12)), Box(Box(true)))
