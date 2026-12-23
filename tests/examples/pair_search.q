// TARGETS: x86-64
// EXPECT: first_pair: no alloc

first_pair(list(int) prices, int budget) {
    for i, j in ((a, b) for a in 0..prices.len() - 1 for b in 0..prices.len() - 1 if a < b) bound(10000) {
        if prices[i] + prices[j] == budget {
            return (i, j)
        }
    }
    return (-1, -1)
}

prices = [12, 7, 30, 18, 5]
print(first_pair(prices, 25))
print(first_pair(prices, 1000))
for label in (f"{size}-{color}" for size in ["S", "M"] for color in ["red", "blue"]) {
    if label == "M-blue" {
        break
    }
    print(label)
}
