// TARGETS: x86-64
// CHECK: <setitem>
class Grid {
    list(int) cells
    int width
    get operator [](int row, int col) { return cells[row * width + col] }
    set operator [](int row, int col, value) { cells[row * width + col] = value }
}
change(int n) {
    mut grid = Grid([0,1,2,3],2)
    grid[1,1] = n
    grid[1,1] += 1
    return grid[1,1]
}
print(change(7))
