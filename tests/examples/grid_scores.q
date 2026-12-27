// TARGETS: x86-64 aarch64 riscv64
// EXPECT: best_cell: no alloc

best_cell(list(int) rows, list(int) cols) {
    mut best = 0
    for score in (product % 7 for product in (r * c for r in rows for c in cols if c != r)) {
        if score > best { best = score }
    }
    return best
}

print(best_cell([2, 3, 5], [1, 4, 6]))
