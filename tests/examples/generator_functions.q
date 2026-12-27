// TARGETS: x86-64 aarch64 riscv64
// EXPECT: total_even: no alloc

evens(list(int) nums) {
    for x in nums { if (x % 2 == 0) { perform Yield(x) } }
}

fib(int n) {
    mut a = 0
    mut b = 1
    for _ in 1..n {
        perform Yield(a)
        let next = a + b
        a = b
        b = next
    }
}

int panic(IntegerOverflow) total_even(list(int) nums) {
    mut sum = 0
    for x in evens(nums) { sum += x }
    return sum
}

for x in fib(10) {
    if (x > 20) { break }
    print(x)
}
print(total_even([1, 2, 3, 4, 5, 6]))
print(sum(x * x for x in evens([1, 2, 3, 4])), [x for x in fib(6) if x % 2 == 1])
