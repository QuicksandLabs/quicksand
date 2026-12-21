// TARGETS: x86-64 aarch64 riscv64
// EXPECT: sum_readings: no alloc

sum_readings(int high) {
    return sum(value for key, value in ((n, n * 10) for n in 1..high if n % 2 == 0) if key > 2)
}

scan(int high) {
    for key, value in ((n, n * n) for n in 1..high if n > 1) bound(2) {
        print(key, value)
        if key == 3 { break }
    }
}

print(sum_readings(8))
scan(6)
print(some v in (n * n for n in 1..6 if n > 2): v == 16)
