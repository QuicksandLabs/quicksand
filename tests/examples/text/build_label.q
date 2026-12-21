// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

version = 42
label = f"sensor-v{version}"
str expected = "sensor-v42"
ascii prefix = "sensor-"
ascii suffix = "v42"
print(label == expected, label.startswith(prefix), label.endswith(suffix))
