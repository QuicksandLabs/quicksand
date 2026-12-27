// TARGETS: x86-64 aarch64 riscv64
// EXPECT: greet: alloc

noinline greet(str name) { return "hello, " + name }

noinline echo(str word) { return word }

noinline repeat(str piece, int times) {
    out = ""
    i = 0
    while i < times {
        out += piece
        i = i + 1
    }
    return out
}

noinline label(bool loud, str name) {
    text = name
    if loud { text = text + "!" }
    return text
}

message = greet("world")
print(message, message.len())
print(echo(message + "?"))
print(label(true, "ready"), label(false, "ready"))
line = repeat("ab", 5)
saved = copy(line)
line += "-done"
print(saved, line)
print(line == "ababababab-done", line.startswith("abab"), line.count("ab"), "-" in line)
total = 0
i = 0
while i < 20000 {
    piece = greet("item") + repeat("x", 50)
    total = total + piece.len()
    i = i + 1
}
print(total)
