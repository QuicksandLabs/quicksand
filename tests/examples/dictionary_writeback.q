// TARGETS: x86-64
// EXPECT: update_prices: effects(alloc, panic)

update_prices(int amount) {
    mut FlatDict(str, int) prices = FlatDict()
    prices["tea"] = 4
    prices["cake"] = 5
    let saved = copy(prices)
    for item, price in prices.items() {
        if item == "tea" { price += amount }
    }
    return prices["tea"] ?? 0, saved["tea"] ?? 0
}

print(update_prices(2))
