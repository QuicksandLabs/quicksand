// TARGETS: x86-64 aarch64 riscv64
// EXPECT: roster: alloc

dataclass Player { str name; int number }

roster(list(Player) team) {
    let line = f"team of {team.len()}: {team}"
    print(line)
    return str(team).len()
}

print(roster([Player("kim", 7), Player("lee", 10)]))
