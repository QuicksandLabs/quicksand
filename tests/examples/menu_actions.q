// TARGETS: x86-64
// EXPECT: run_menu: no alloc

dataclass MenuItem { str label; fn(int) -> int panic action }

double_it(int score) { return score * 2 }

run_menu(list(MenuItem) items, int score) {
    mut current = score
    for item in items {
        current = item.action(current)
        print(item.label, current)
    }
    return current
}

mut list(MenuItem) items = [MenuItem("double", double_it)]
items.append(MenuItem("bonus", (score) { return score + 5 }))
items.append(MenuItem("cap", (score) { return 50 if score > 50 else score }))
print("final", run_menu(items, 20))
