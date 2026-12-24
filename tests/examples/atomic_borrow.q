// TARGETS: x86-64 aarch64 riscv64
// EXPECT: change: no alloc

sample(atomic int *cell) { return cell->load(acquire) }
change(atomic int *cell, int next) {
    cell->store(next, release)
    return sample(cell)
}
demo() {
    atomic int count = 6
    print(change(&count, 18), count.load())
}
demo()
