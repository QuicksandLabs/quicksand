// TARGETS: x86-64 aarch64 riscv64
// EXPECT: read: no alloc

generic U
struct Box { U item }
generic V
struct Envelope { Box(V) content; int serial }
generic T
T read(Envelope(T) envelope) { return envelope.content.item }
generic T
Box(T) unpack(Envelope(T) envelope) { return envelope.content }
show(Envelope(int) count, Envelope(bool) ready) {
    print(read(count), read(ready), unpack(count).item, count.serial)
}
show(Envelope(Box(12), 7), Envelope(Box(true), 9))
