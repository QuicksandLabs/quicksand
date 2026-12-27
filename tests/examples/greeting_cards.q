// TARGETS: x86-64 aarch64 riscv64
// EXPECT: cards: alloc

cards(str sender, int count) {
    let lines = (f"Card {n} of {count}, from {sender}" for n in 1..count)
    for line in lines {
        print(line)
    }
}

cards("Sam", 3)
