// TARGETS: x86-64
// EXPECT: sample_history: frame <= 400

sample_history(int n) {
    list(int16) scores = []
    for i in 1..n { scores.append((int16)(i * 3 - 10)) }
    snapshots = copy(scores)
    scores.append(99)
    print("current:", scores)
    print("snapshot:", snapshots)
    list(float) readings = [1.25, 2.5, -0.25]
    print("readings:", readings)
}
sample_history(5)
