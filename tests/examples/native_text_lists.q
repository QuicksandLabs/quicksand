// TARGETS: x86-64 aarch64 riscv64
// EXPECT: tags: alloc
noinline tags(int n) {
    mut list(str) out = []
    for i in 0..n { out.append("tag" + str(i * 3)) }
    return out
}
noinline width(list(str) words) {
    mut total = 0
    for word in words { total += word.len() }
    return total
}
mut names = tags(4)
names.insert(1, "first")
let last = names.pop()
names[0] = "zero"
names.reverse()
names.extend(tags(2))
let kept = copy(names)
names[1] = "changed"
print(names, kept, last, width(kept))
print(names[1:4].join("+"), names.join(", ").len())
mut dict(str, int) counts = {}
for name in kept { counts[name] = name.len() }
print(counts.keys().join(" "), counts.values())
