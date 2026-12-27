// TARGETS: x86-64 aarch64 riscv64
// EXPECT: label: alloc
dataclass Badge { str name; int level; str title }
noinline label(str name, int level) {
    return Badge(name + "#" + str(level), level, "rank " + str(level * 2))
}
noinline halves(str text) { return (copy(text[0:2]), text[2:]) }
mut total = 0
for level in 1..4 {
    let badge = label("ada", level)
    total += badge.name.len() + badge.title.len()
    print(badge, halves(badge.title))
}
print(total)
