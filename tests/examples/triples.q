// TARGETS: x86-64
// EXPECT: main: alloc

let limit = int.parse("20")
let triples = [(a, b, c) for a in 1..limit for b in a..limit for c in b..limit if a * a + b * b == c * c]
print(triples.len(), triples[0], triples[-1])
let pairs = {f"{a}x{b}": a * b for a in 2..3 for b in 2..3}
print(pairs)
print(sum(a * b for a in 1..limit for b in 1..a if (a + b) % 7 == 0))
