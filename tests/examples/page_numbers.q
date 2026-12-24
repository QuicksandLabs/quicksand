// TARGETS: x86-64 aarch64 riscv64
// EXPECT: pages: no alloc

pages(int per_page, int total) {
    last = floordiv(total + per_page - 1, per_page)
    starts = (1 + (page - 1) * per_page for page in 1..last)
    print("first page starts at", starts.next() ?? 0)
    for start in starts {
        print("next page starts at", start)
    }
}

pages(25, 80)
pages(10, 10)
