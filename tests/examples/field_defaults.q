// TARGETS: x86-64 aarch64 riscv64
// EXPECT: total: no alloc

dataclass Order { qty = 1; price = 250; express = false; int discount = 0 }

class Tally {
    count = 0
    sum = 0
    handle {
        Add(n), k => { count += 1; sum += n; k(sum) }
    }
}

total(Order o) {
    base = o.qty * o.price - o.discount
    return base + 500 if o.express else base
}

record() {
    perform Add(total(Order()))
    perform Add(total(Order(qty = 3)))
    return perform Add(total(Order(2, 100, true, 50)))
}

apply (t = Tally()) { print(record()) }
