// TARGETS: x86-64
// EXPECT: neighbours: no alloc

dataclass Cell { bool alive; int age }

int panic neighbours(list(list(Cell)) board, int row, int col) {
    let rows = board.len()
    let cols = board[0].len()
    mut count = 0
    for r in row - 1..row + 1 {
        for c in col - 1..col + 1 {
            let inside = 0 <= r < rows && 0 <= c < cols
            if inside && !(r == row && c == col) && board[r][c].alive { count += 1 }
        }
    }
    return count
}

mut board = [[Cell(false, 0) for c in 0..4] for r in 0..4]
board[2][1].alive = true
board[2][2].alive = true
board[2][3].alive = true
mut list(list(Cell)) next = []
for r in 0..4 {
    mut list(Cell) line = []
    for c in 0..4 {
        let n = neighbours(board, r, c)
        let alive = n == 3 || (board[r][c].alive && n == 2)
        line.append(Cell(alive, board[r][c].age + 1 if alive else 0))
    }
    next.append(line)
}
for line in next {
    print([str(1 if cell.alive else 0) for cell in line].join(""))
}
print(next[2][2])
