// TARGETS: x86-64
// EXPECT: pair: no alloc
sum_rest(int ...xs) { return xs.sum() }
combine(int a, int b, int c) { return a+b+c }
pair(int x, int y) {
    let values = (x,y)
    return combine(1,...values)
}
relay(list(int) xs) { return sum_rest(3,...xs,7) }
generic T
first(T ...xs) { return xs[0] }
print(pair(8,9), relay([1,2]), first(1,2.5))
