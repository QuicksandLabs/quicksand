// TARGETS: x86-64 aarch64 riscv64
// EXPECT: make: no alloc

generic T
struct Box { T item }
generic T
struct Envelope { Box(T) content; T key }
generic T
struct Pair { T first; T second }

make(box, key) { return Envelope(content=box, key=key) }
with_default(value) { return Pair(1, value) }
show(int count, bool ready) {
    print(make(Box(count), count).content.item, make(Box(ready), ready).key)
    print(with_default((uint8)count).first, with_default((uint8)count).second)
}
show(12, true)
