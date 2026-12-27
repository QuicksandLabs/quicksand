// TARGETS: x86-64 aarch64 riscv64
// EXPECT: tally: alloc
noinline tally(list(int) rolls) {
    dict(int, int) counts = {}
    for r in rolls { counts[r] = (counts.get(r) ?? 0) + 1 }
    return counts
}

noinline seen(list(int) rolls) {
    set(int) faces = set(int)()
    for r in rolls { faces.add(r) }
    return faces
}

rolls = [3, 5, 3, 6, 1, 3, 5]
counts = tally(rolls)
faces = seen(rolls)
print(counts, counts.len(), counts[3], 2 in counts, faces, 6 in faces)
kept = copy(counts)
print(counts.pop(5), counts, kept == counts, kept.len())
for face, n in kept.items() { if n > 1 { print(face, n) } }
dict(bool, double) ratios = {true: 0.5}
ratios[false] = 2.25
print(ratios)
