// TARGETS: x86-64
// EXPECT: sample: no alloc, stack <= 256
// EXPECT: smooth: no alloc
sample(int i) {
    return (i * 7919) % 4093 - 2046
}

smooth(list(int) samples, int i) {
    if i == 0 || i == samples.len() - 1 {
        return samples[i]
    }
    return floordiv(samples[i - 1] + 2 * samples[i] + samples[i + 1], 4)
}

const n = 16001
int samples[n]
int filtered[n]
par for first_touch (i = 0; i < samples.len(); i++) {
    samples[i] = sample(i)
}
par for grain=adaptive i in 0..n-1 {
    filtered[i] = smooth(samples, i)
}
long energy = 0
par for det(grain=257) i in 0..n-1 reduce(+) {
    energy += filtered[i] * filtered[i]
}
print(filtered[0], filtered[8000], filtered[-1], energy)

test "boundaries retain original samples" {
    values = [-7, 1, 4, -2]
    assert smooth(values, 0) == -7
    assert smooth(values, 1) == -1
    assert smooth(values, 3) == -2
}
