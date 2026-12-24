// TARGETS: x86-64 aarch64 riscv64
// EXPECT: seats: no alloc

seats(int rows, int per_row) {
    places = ((1 + floordiv(n, per_row), 1 + n % per_row) for n in 0..rows * per_row - 1)
    print("first seat", places.next() ?? (0, 0))
    for row, seat in places {
        if seat == 1 { print("row", row, "starts") }
    }
}

seats(3, 4)
