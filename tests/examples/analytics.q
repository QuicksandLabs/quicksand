// TARGETS: x86-64
// EXPECT: sum_positive: no bounds check, no alloc, stack <= 256
// EXPECT: median: copy
// EXPECT: main: view
sum_positive(list(int) values) {
    total = 0
    for value in values {
        if value > 0 {
            total += value
        }
    }
    return total
}

median(list(int) values) {
    if values.len() == 0 {
        return none
    }
    ordered = values.sorted()
    center = floordiv(ordered.len(), 2)
    if ordered.len() % 2 == 1 {
        return (double) ordered[center]
    }
    return ((double) ordered[center - 1] + ordered[center]) / 2
}

data = [4, -5, 2, 11, 7, 3]
print(sum_positive(data), median(data))
print(median(data[:0]) ?? 0.0)
print(data)

test "median preserves source order" {
    values = [7, 3, -4]
    assert median(values) == 3.0
    assert values[0] == 7
}

test "the empty sum is zero" {
    assert sum_positive([]) == 0
}
