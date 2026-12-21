// TARGETS: x86-64
// EXPECT: replay: no alloc
// EXPECT: main: alloc

dataclass Score { int home; int away; int fouls }

replay(fn(int) -> void panic record_play, list(int) plays) {
    for play in plays {
        record_play(play)
    }
}

mut score = Score(0, 0, 0)
let record_play = (int play) {
    if play > 0 { score.home += play }
    else if play < 0 { score.away -= play }
    else { score.fouls += 1 }
}
replay(record_play, [2, -3, 0, 3, -2, 0, 1])
print(score.home, score.away, score.fouls)
