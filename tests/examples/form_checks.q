// TARGETS: x86-64 aarch64 riscv64
// EXPECT: valid: no alloc

generic T
dataclass Check { T bound; fn(T, T) -> bool panic passes }

generic T
valid(Check(T) check, T value) {
    return check.passes(value, check.bound)
}

at_least(int value, int bound) { return value >= bound }

let age = Check(18, at_least)
let height = Check(2.5, (value, bound) { return value <= bound })
print(valid(age, 21), valid(age, 16))
print(valid(height, 1.8), valid(height, 2.6))
