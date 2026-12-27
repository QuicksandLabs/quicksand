// TARGETS: x86-64 aarch64 riscv64
// EXPECT: hottest: no alloc

union Op { Load(int register, int value); Add(int into, int from); Halt() }
dataclass Line { int number; Op op; int hits }

hottest(list(Line) program) {
    mut best = 0
    for line in program {
        if line.hits > program[best].hits { best = line.number }
    }
    return best
}

mut soa program = [Line(0, Load(1, 40), 0), Line(1, Load(2, 2), 0), Line(2, Add(1, 2), 0), Line(3, Halt(), 0)]
mut registers = [0, 0, 0]
for line in program {
    line.hits += line.number
    match line.op {
        Load(register, value) => registers[register] = value
        Add(into, from) => registers[into] += registers[from]
        Halt() => break
    }
}
print(registers[1], hottest(program), program[2])
