// TARGETS: x86-64 aarch64 riscv64
// EXPECT: invoice: alloc

invoice(int count, int price) {
    let lines = ("line " + str(n) + ": " + str(n * price) for n in 1..count)
    print(lines.next() ?? "no lines")
    for line in lines {
        print(line)
    }
}

invoice(3, 25)
