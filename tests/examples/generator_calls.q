// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

edge(int row, int width) {
    perform Yield(row * width)
    perform Yield(row * width + width - 1)
}

border(int rows, int width) {
    for r in 0..rows - 1 {
        if (r == 0 || r == rows - 1) {
            for c in 0..width - 1 { perform Yield(r * width + c) }
        } else {
            edge(r, width)
        }
    }
}

let cells = border(4, 3)
mut shown = 0
for cell in cells {
    print(cell)
    shown += 1
    if (shown == 4) { break }
}
mut rest = 0
for cell in cells { rest += cell }
print(rest)
print(sum(border(3, 3)))
