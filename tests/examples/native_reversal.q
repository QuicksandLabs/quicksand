// TARGETS: x86-64 aarch64 riscv64
// EXPECT: bytes: alloc
// CHECK x86-64: <rt_unique_reverse_native16>
// CHECK x86-64: <rt_unique_reverse_native_byte>
noinline bytes(str text) { return text.reversed() }
noinline wide(utf16 text) { return text.reversed() }
print(bytes("abcd"), wide("é😀中"))
