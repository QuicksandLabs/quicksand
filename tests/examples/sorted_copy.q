// TARGETS: x86-64 aarch64 riscv64
// EXPECT: copy_sorted: alloc

copy_sorted(list(int8) values) { return values.sorted() }
deny(list(int8) values) heap(0) { return copy_sorted(values) }
let list(int8) original = [4, -1, 4, 2]
print(copy_sorted(original), original)
match deny(original) {
    ok(result) => print("unexpected", result)
    err(OutOfMemory _) => print("no memory", original)
}
