// TARGETS: x86-64 aarch64 riscv64
// EXPECT: schedule: no alloc

schedule(int teams) {
    mut games = 0
    for game in ((home, away) for home in 1..teams for away in home + 1..teams) invariant games >= 0 {
        games += 1
        print(game)
    }
    return games
}

print("games", schedule(4))
