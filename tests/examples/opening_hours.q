// TARGETS: x86-64 aarch64 riscv64
// EXPECT: report: no alloc

dataclass Hours { int open; int close
    contains(int hour) { return open <= hour && hour < close }
}

report(Hours shop, int hour) {
    if hour in shop {
        print(hour, "open")
    } else {
        print(hour, "closed")
    }
}

let shop = Hours(9, 17)
for hour in [8, 9, 16, 17] {
    report(shop, hour)
}
