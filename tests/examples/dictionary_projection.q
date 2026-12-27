// TARGETS: x86-64 aarch64 riscv64
// EXPECT: selected_total: no alloc

selected_total(table) {
    mut total = 0
    for chosen, cost in table.items() {
        if chosen { total += cost }
    }
    return total
}

table = {false: 100, true: 7}
print(selected_total(table), table.keys().len(), table.values().len())
