// TARGETS: x86-64
// EXPECT: points: no alloc

dataclass Result { str opponent; int scored; int conceded }
dataclass Team { str name; list(Result) results }

int panic points(Team team) {
    mut total = 0
    for r in team.results {
        if r.scored > r.conceded { total += 3 }
        else if r.scored == r.conceded { total += 1 }
    }
    return total
}

mut league = [Team("Harbour", []), Team("Hills", []), Team("Coast", [])]
league[0].results.append(Result("Hills", 2, 1))
league[1].results.append(Result("Harbour", 1, 2))
league[1].results.append(Result("Coast", 0, 0))
league[2].results.append(Result("Hills", 0, 0))
league[2].results[0].scored = 3
for team in league {
    print(team.name, points(team), team.results.len())
}
