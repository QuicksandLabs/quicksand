// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_unique_format_native_parts_plain>
noinline format_reading(str sensor, int n, bool good) { return f"{sensor}: {n} ({good})" }
print(format_reading("temperature",42,true))
