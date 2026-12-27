// TARGETS: x86-64 aarch64 riscv64
// EXPECT: roster: alloc
struct Score { int points; bool counted }
struct Entry { Score score; uint16 lap }

noinline counted(list(Score) scores) {
    total = 0
    for s in scores { if s.counted { total = total + s.points } }
    return total
}

noinline roster(int n) {
    list(Score) out = []
    for i in 0..n { out.append(Score(i * 3, i % 2 == 0)) }
    return out
}

scores = roster(10)
scores[3] = Score(100, true)
list(Entry) laps = []
for i in 0..6 { laps.append(Entry(Score(i, true), (uint16)(i * i))) }
laps[2].lap = 77
sum = 0
for e in laps { sum = sum + e.score.points + e.lap }
kept = copy(scores)
kept[0] = Score(9, true)
print(counted(scores), scores.len(), sum, laps[5].lap, counted(kept))
print(Score(6, true) in scores, scores[:3])
