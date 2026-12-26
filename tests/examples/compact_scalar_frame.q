// TARGETS: x86-64 aarch64 riscv64
// EXPECT: report: frame <= 192

report() stack(1024) {
    print(int.parse("37") + 5, "balance".len())
}
report()
