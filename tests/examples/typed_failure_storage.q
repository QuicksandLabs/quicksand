// TARGETS: x86-64
// EXPECT: read: alloc

struct BadField {
    str name
    int line
}
struct Rejected { list(int) codes }

noinline int err(BadField | Rejected | OutOfMemory) panic read(str text, int line) {
    if text == "" { return err(Rejected([line, line * 2])) }
    if !text.startswith("n=") { return err(BadField("field " + text, line)) }
    return text.len() - 2
}

int err(BadField | OutOfMemory) panic total(list(str) rows) {
    int sum = 0
    int line = 0
    for row in rows {
        line += 1
        match read(row, line) {
            ok(n) => sum += n
            err(Rejected r) => sum += sum(r.codes)
        }
    }
    return sum
}

match total(["n=four", "", "n=five"]) {
    ok(n) => print("total", n)
    err(BadField b) => print(b.name, "on line", b.line)
}
match total(["n=four", "size=nine", "n=five"]) {
    ok(n) => print("total", n)
    err(BadField b) => print(b.name, "on line", b.line)
}
