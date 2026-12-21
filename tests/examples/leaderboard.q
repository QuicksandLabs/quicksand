// TARGETS: x86-64
// EXPECT: main: alloc

dataclass Entry { str player; int points; int seconds }

mut board = [Entry("ana", 40, 95), Entry("ben", 55, 120), Entry("cy", 40, 80), Entry("dee", 55, 110)]
board.sort(key = (e) { return (e.points, -e.seconds) }, reverse = true)
for e in board {
    print(e.player, e.points, e.seconds)
}
let fastest = board.sorted(key = (e) { return e.seconds })
print(fastest[0].player)
print([e.player for e in board].sorted(key = (name) { return (name.len(), name) }))
print(board.max(key = (e) { return e.seconds }).player, board.min(key = (e) { return e.seconds }).player)
