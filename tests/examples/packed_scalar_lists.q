// TARGETS: x86-64 aarch64 riscv64
// EXPECT: collect: frame <= 272

collect() {
    values = [i for i in 1..5]
    saved = copy(values)
    values[0] = 99
    values.append(7)
    total = 0
    for item in saved { total += item }
    print(values[0], values[-1], values.len(), saved[0], total)
}
collect()
