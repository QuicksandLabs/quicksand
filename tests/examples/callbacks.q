// TARGETS: x86-64
// EXPECT: apply_twice: no alloc
// EXPECT: count_matching: no alloc
// EXPECT: run_stages: no alloc
apply_twice(f, x) {
    return f(f(x))
}

count_matching(list(int) values, keep) {
    total = 0
    for value in values {
        if keep(value) {
            total += 1
        }
    }
    return total
}

run_stages(list(fn(int) -> int panic) stages, int start) {
    value = start
    for stage in stages {
        value = stage(value)
    }
    return value
}

generic T, U
map_all(list(T) values, fn(T) -> U panic f) {
    mut list(U) out = []
    for value in values {
        out.append(f(value))
    }
    return out
}

generic T
run_all(list(fn(T) -> T panic) steps, T start) {
    value = start
    for step in steps {
        value = step(value)
    }
    return value
}

readings = [3, -4, 12, 7]
print(apply_twice((v) { return v * 2 }, 5))
print(count_matching(readings, (v) { return v > 0 }))
limit = 5
print(count_matching(readings, (v) { return v > limit }))
allowed = [3, 7]
print(count_matching(readings, (v) { return v in allowed }))
list(fn(int) -> int panic) stages = [(v) { return v + limit }, (v) { return v * 2 }]
print(run_stages(stages, 1))
print(map_all(readings, (v) { return v > limit }))
print(run_all(stages, 2))
