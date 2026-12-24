// TARGETS: x86-64
// EXPECT: show: no alloc

evens(list(int) xs, str tag) {
    for x in xs {
        if (x % 2 == 0) { perform Yield(x + tag.len()) }
    }
}

pick(list(int) xs) { return evens(xs, "") }

show(g) {
    for x in g { print(x) }
}

make() {
    mut d = [1, 2, 3]
    let g = pick(d)
    d.append(8)
    return g
}

let g = evens([1, 2, 4], "ab")
show(g)
show(evens([6, 7, 8], ""))
mut m = make()
print(m.next() ?? -1)
print(m.next() ?? -1)
