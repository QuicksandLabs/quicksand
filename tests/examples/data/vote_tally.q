// TARGETS: x86-64
// EXPECT: tally: alloc

tally(list(str) votes) {
    mut dict(str, int) counts = {}
    for v in votes {
        counts[v] = (counts.get(v) ?? 0) + 1
    }
    return counts
}

counts = tally(["oak", "elm", "oak", "ash", "oak", "elm"])
for name, n in counts.items().sorted() {
    print(name, n)
}
print(counts.items())
print(tally(["fir", "fir"]).items())
