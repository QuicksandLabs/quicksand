// TARGETS: x86-64 aarch64 riscv64
// EXPECT: restock: alloc

dataclass Stock { str item; int count; int minimum }

restock(list(Stock) shelf) {
    let missing = (s.item + " needs " + str(s.minimum - s.count) for s in shelf if s.count < s.minimum)
    print(missing.next() ?? "nothing to order")
    for line in missing {
        print(line)
    }
}

restock([Stock("tea", 2, 5), Stock("rice", 9, 4), Stock("salt", 0, 1)])
