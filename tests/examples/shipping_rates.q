// TARGETS: x86-64
// EXPECT: quote: no alloc

flat(int grams) { return 500 }

quote(list((str, fn(int) -> int panic)) carriers, int grams) {
    mut best = 1000000
    for name, price in carriers {
        let cost = price(grams)
        print(name, cost)
        if cost < best { best = cost }
    }
    return best
}

let list((str, fn(int) -> int panic)) carriers = [("flat", flat), ("weight", (grams) { return 100 + floordiv(grams, 2) })]
print("cheapest", quote(carriers, 600))
print("cheapest", quote(carriers, 1200))
