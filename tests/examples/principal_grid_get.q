// TARGETS: x86-64
// CHECK: <getitem>
struct Grid {
    list(int) cells
    int width
    get operator [](uint8 row, uint8 col) { return cells[(int)row * width + (int)col] }
}
read_cell(grid, row, col) { return grid[row,col] }
print(read_cell(Grid([0,1,2,3],2), (uint8)1, (uint8)1))
