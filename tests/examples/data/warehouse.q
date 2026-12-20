// TARGETS: x86-64
// EXPECT: replenish: effects(alloc, panic, db.read, db.write)
// EXPECT: main: owner memory:warehouse.q#1
#import <db>
dataclass Bin {
    int stock
}

replenish(store) {
    return store.transaction(isolation=serializable, body=tx => {
        source = tx.get(Bin, 1)
        destination = tx.get(Bin, 2)
        count = 10 - destination.stock
        if count <= 0 || source.stock < count { return none }
        tx.put("bin", 1, Bin(source.stock - count))
        tx.put("bin", 2, Bin(destination.stock + count))
        return destination.stock + count
    })
}

warehouse = db.memory()
warehouse.put("bin", 1, Bin(12))
warehouse.put("bin", 2, Bin(4))
print(replenish(warehouse))
print(replenish(warehouse) ?? -1)
print(warehouse.get(Bin, 1).stock, warehouse.get(Bin, 2).stock)
