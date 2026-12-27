// TARGETS: x86-64 aarch64 riscv64
// EXPECT: fields: alloc
noinline fields(str line, str sep) {
    mut list(str) words = []
    for part in line.split(sep) { words.append(copy(part)) }
    words.sort()
    return words
}
let row = "pear,fig,apple" + ",fig"
let words = fields(row, ",")
print(words, "fig" in words, "kiwi" in words, words.count("fig"), words.index("pear"))
print(row.split(",", 1), words == fields("fig,pear,fig,apple", ","))
