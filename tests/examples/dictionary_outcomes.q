// TARGETS: x86-64 aarch64 riscv64
// EXPECT: lookup: no alloc

lookup(dict(str,int) points, str name) { return points.get(name) }
indexed(points, name) { return points[name] }
keys(dict(str,int) points) { return points.keys() }
values(dict(str,int) points) { return points.values() }
without_heap(dict(str,int) points) heap(0) { return values(points) }
find(dict(str,int) points, str name) {
    return (indexed(points, name) ?? 0) + (lookup(points, name) ?? 0)
}
points = {"west": 3, "east": 7}
print(find(points, "east"), find(points, "north"))
print(keys(points), values(points))
match without_heap(points) {
    ok(unexpected) => print(unexpected)
    err(OutOfMemory _) => print("no memory", points)
}
