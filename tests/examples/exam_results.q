// TARGETS: x86-64 aarch64 riscv64
// EXPECT: passed: alloc

passed(dict(str, int) scores, int mark) {
    let names = (name + " (" + str(score) + ")" for name, score in scores.items() if score >= mark)
    print("top", names.next() ?? "nobody")
    for name in names {
        print("also", name)
    }
}

passed({"ana": 72, "bo": 41, "cy": 88}, 50)
