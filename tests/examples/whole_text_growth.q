// TARGETS: x86-64 aarch64 riscv64
// EXPECT: report: frame <= 272

report(bool severe) {
    prefix = "note:"
    if severe { prefix = "alert:" }
    message = prefix + " ready"
    saved = copy(message)
    message += "!"
    print(saved, message)
}
report(false)
report(true)
