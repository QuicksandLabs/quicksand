// TARGETS: x86-64 aarch64 riscv64
// EXPECT: measure: no alloc

union Reading { First(int amount); Second(int amount); Missing() }

measure(Reading input) {
    match input {
        First(amount) | Second(amount) if amount > 0 => { return amount }
        First(_) | Second(_) => { return 0 }
        Missing() => { return -1 }
    }
}

print(measure(First(8)), measure(Second(-2)), measure(Missing()))
