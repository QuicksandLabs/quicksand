// TARGETS: x86-64
// EXPECT: primes: alloc, effects(alloc, panic)
primes(int limit) {
    list(int) result = []
    if limit < 2 {
        return result
    }
    flags = [true for i in 0..limit]
    for n in 2..limit {
        if !flags[n] {
            continue
        }
        result.append(n)
        if n <= floordiv(limit, n) {
            for (k = n * n; k <= limit; k += n) {
                flags[k] = false
            }
        }
    }
    return result
}

print(primes(50))

test "prime counts" {
    assert primes(1).len() == 0
    assert primes(2).len() == 1
    assert primes(1000).len() == 168
    assert primes(10000).len() == 1229
}
