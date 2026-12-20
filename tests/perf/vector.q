generate(int count, wrap int seed) {
    list(wrap int) items = []
    for i in 1..count {
        seed = seed * 1664525 + 1013904223
        items.append(seed)
    }
    return items
}

compute(int count, wrap int seed) {
    wrap int mix = 0
    for i in 1..count {
        seed = seed * 1664525 + 1013904223
        mix ^= seed
    }
    return mix
}

task = int.parse(read_line(stdin))
count = int.parse(read_line(stdin))
seed = (wrap int) int.parse(read_line(stdin))
if task == 0 {
    print(compute(count, seed))
    return
}
items = generate(count, seed)
if task == 1 {
    print(items.sum())
} else if task == 2 {
    copied = copy(items)
    copied.extend(items)
    print(copied.sum())
} else if task == 3 {
    items.sort()
    print(items[0], items[floordiv(count, 2)], items[-1])
} else {
    wrap int checksum = 0
    for i in 1..16 {
        for x in items {
            checksum += x
        }
    }
    print(checksum)
}
