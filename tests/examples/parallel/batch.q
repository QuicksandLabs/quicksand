// TARGETS: x86-64
// EXPECT: reading: no alloc, effects(none)
// EXPECT: positive_sum: effects(alloc, panic, thread.spawn)
#from <stdio> import read_line, stdin

reading(tainted str text) {
    n = int.parse(text.strip())
    if n < -2000 || n > 2000 {
        return err("reading out of range")
    }
    return n
}

positive_sum(list(int) data, int offset) {
    long total = 0
    par for det(grain=127) (i = 0; i < data.len(); i++) reduce(+) {
        adjusted = data[i] - offset
        if adjusted > 0 {
            total += adjusted
        }
    }
    return total
}

list(int) samples = []
rejected = 0
while true bound(100001) {
    line = read_line(stdin, max=64) ?? break
    match reading(line) {
        ok(n) => samples.append(n)
        err(_) => rejected++
    }
}
print(samples.len(), rejected, positive_sum(samples, 25))

test "offset and empty batches" {
    data = [-2000, 25, 27, 2000]
    assert positive_sum(data, 25) == 1977
    assert positive_sum(data[:0], 25) == 0
}
