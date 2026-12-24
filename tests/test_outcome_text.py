from support import CompilerCase


class OutcomeCase(CompilerCase):
    def outputs(self, samples, targets=("v1", "v3")):
        for target in targets:
            for stdin, expected in samples.items():
                with self.subTest(target=target, stdin=stdin):
                    self.assertEqual(self.command("run", "--target=" + target, stdin=f"{stdin}\n".encode()).stdout,
                                     expected.encode())

    def uncaught(self, stdin, expected):
        for target in ("v1", "v3"):
            with self.subTest(target=target, stdin=stdin):
                result = self.command("run", "--target=" + target, stdin=f"{stdin}\n".encode(), status=1)
                self.assertEqual((result.stdout, result.stderr), (b"", expected.encode()))

    def identical_builds(self):
        binaries = []
        for arguments in (("--no-cache", "-j1"), ("--no-cache", "-j4"), ("-j1",), ("-j4",)):
            self.command("build", *arguments)
            binaries.append((self.work / "main").read_bytes())
        self.assertEqual(len(set(binaries)), 1)


class OutcomeText(OutcomeCase):
    def test_failure_carries_literal_heap_and_parameter_text(self):
        self.source("""dataclass FileNotFound { str path; int code }
int err(FileNotFound | OutOfMemory) load(str path, int n) {
    if n == 1 { err(FileNotFound("config.txt", n)) }
    if n == 2 { err(FileNotFound("dir/" + path, n)) }
    if n == 3 { err(FileNotFound(path, n)) }
    if n == 4 { err(FileNotFound("", n)) }
    return n
}
n = read_int(stdin)
name = "file" + str(n)
match load(name, n) {
    ok(v) => print("ok", v)
    err(FileNotFound e) => print(e.path, e.code, e.path.len(), name)
    err(e) => print(e)
}
""")
        self.outputs({0: "ok 0\n", 1: "config.txt 1 10 file1\n", 2: "dir/file2 2 9 file2\n",
                      3: "file3 3 5 file3\n", 4: " 4 0 file4\n"})
        self.identical_builds()

    def test_every_kind_of_text_becomes_an_independent_payload(self):
        self.source("""struct Row { int n; str[16] name }
struct Gone { str name; int n }
noinline int err(Gone) look(str name, int n) {
    if n > 3 { err(Gone(name, n)) }
    return n
}
fixed(int n) {
    str[16] text = "a,b,c"
    if n > 3 { err(Gone(text, n)) }
    return n
}
joined(int n) {
    text = f"<{n}>"
    if n > 3 { err(Gone(text, n)) }
    return n
}
direct(int n) {
    if n > 3 { err(Gone(f"[{n}]", n)) }
    return n
}
caught(int n) {
    xs = [1, 2, 3]
    match xs[n] {
        ok(v) => return v
        panic(p) => err(Gone(p, n))
    }
}
n = read_int(stdin)
rows = [Row(1, "alpha"), Row(n, "beta")]
match look(rows[1].name, n) {
    ok(v) => print("ok", v)
    err(Gone g) => {
        rows = [Row(5, "other")]
        print(g.name, g.n, rows[0].name)
    }
}
print(match fixed(n) { ok(v) => str(v) err(Gone g) => g.name err(e) => e })
print(match joined(n) { ok(v) => str(v) err(Gone g) => g.name err(e) => e })
print(match direct(n) { ok(v) => str(v) err(Gone g) => g.name err(e) => e })
print(match caught(n) { ok(v) => str(v) err(Gone g) => g.name + str(g.name.len()) err(e) => e })
""")
        self.outputs({2: "ok 2\n2\n2\n2\n3\n", 7: "beta 7 other\na,b,c\n<7>\n[7]\nOutOfBounds11\n"})

    def test_payload_does_not_share_later_edits(self):
        self.source("""struct Gone { str name; int n }
int err(Gone) look(Gone g) {
    if g.n > 3 { err(g) }
    return g.n
}
n = read_int(stdin)
g = Gone("name" + str(n), n)
match look(g) {
    ok(v) => print("ok", v)
    err(Gone caught) => {
        g.name += "!"
        print(caught.name, g.name)
        edited = copy(caught)
        edited.name += "?"
        print(caught.name, edited.name, g.name)
    }
}
print(g.name)
""")
        self.outputs({1: "ok 1\nname1\n", 7: "name7 name7!\nname7 name7? name7!\nname7!\n"})

    def test_reordered_rows_and_both_result_forms_keep_ownership(self):
        self.source("""struct Gone { str name }
struct Busy { int id; str owner; bool hard; str reason }
int err(Gone | Busy | OutOfMemory) take(int n) {
    if n == 1 { err(Gone("g" + str(n))) }
    if n > 3 { err(Busy(n, "me" + str(n), true, "fixed")) }
    return n
}
int err(OutOfMemory | Busy | Gone) panic(IntegerOverflow) relay(int n) { return take(n) - 1 }
int err(Gone | OutOfMemory) small(int n) {
    if n > 3 { err(Gone("small" + str(n))) }
    return n
}
int err(OutOfMemory | Gone) panic(IntegerOverflow) forward(int n) { return small(n) - 1 }
n = read_int(stdin)
match relay(n) {
    ok(v) => print("ok", v)
    err(Gone g) => print("gone", g.name)
    err(Busy b) => print("busy", b.id, b.owner, b.hard, b.reason)
    err(e) => print(e)
}
match forward(n) {
    ok(v) => print("ok", v)
    err(Gone g) => print("gone", g.name)
    err(e) => print(e)
}
""")
        self.outputs({1: "gone g1\nok 0\n", 2: "ok 1\nok 1\n", 7: "busy 7 me7 true fixed\ngone small7\n"})
        report = self.command("layout").stdout.decode()
        self.assertIn("err(Gone)   tag 0x8000   8 payload bytes   alignment 8", report)
        self.assertIn("err(Busy)   tag 0x8001   32 payload bytes   alignment 8", report)
        self.identical_builds()

    def test_wrapping_and_rethrowing_move_the_text(self):
        self.source("""struct Gone { str name }
struct Worse { str name; Gone inner; int depth }
int err(Gone | OutOfMemory) take(int n) {
    if n > 3 { err(Gone("g" + str(n))) }
    return n
}
int err(Worse | OutOfMemory) wrap(int n) {
    match take(n) {
        ok(v) => return v
        err(Gone g) => err(Worse("w" + g.name, g, n))
    }
}
int err(OutOfMemory | Worse) again(int n) {
    match wrap(n) {
        ok(v) => return v
        err(Worse w) => err(w)
    }
}
n = read_int(stdin)
match again(n) {
    ok(v) => print(v)
    err(Worse w) => print(w, w.inner.name.len())
    err(e) => print(e)
}
""")
        self.outputs({2: "2\n", 7: "Worse(name=wg7, inner=Gone(name=g7), depth=7) 2\n"})

    def test_unread_payloads_are_released(self):
        self.source("""struct Gone { str name; str other }
struct Odd { int n; str text }
int err(Gone | Odd | OutOfMemory) take(int n) {
    if n > 5 { err(Odd(n, "o" + str(n))) }
    if n > 3 { err(Gone("g" + str(n), "h" + str(n))) }
    return n
}
n = read_int(stdin)
match take(n) { ok(v) => print(v) err(_) => print("any") }
match take(n) { ok(v) => print(v) _ => print("other") }
match take(n) { ok(v) => print(v) err(Gone _) => print("gone") err(Odd _) => print("odd") err(e) => print(e) }
match take(n) { ok(v) => print(v) err(Gone g) => print(g.other) err(_) => print("rest") }
total = 0
for i in 0..n {
    match take(i) { ok(v) => total += v err(_) => total += 100 }
}
print(total)
""")
        self.outputs({2: "2\n2\n2\n2\n3\n", 4: "any\nother\ngone\nh4\n106\n", 7: "any\nother\nodd\nrest\n406\n"})

    def test_loop_slots_replace_earlier_payloads(self):
        self.source("""struct Gone { str name; int at }
int err(Gone | OutOfMemory) take(int n) {
    if n % 3 == 0 { err(Gone("item " + str(n), n)) }
    return n
}
n = read_int(stdin)
total = 0
last = "none"
for i in 0..n {
    match take(i) {
        ok(v) => total += v
        err(Gone g) => {
            last = g.name
            total += g.at * 100
        }
        err(e) => print(e)
    }
}
print(total, last)
""")
        self.outputs({0: "0 item 0\n", 7: "919 item 6\n"})

    def test_failure_caught_in_its_own_function(self):
        self.source("""struct Gone { str name; int n }
work(int n) {
    g = Gone("keep" + str(n), n)
    text = match (err(g) if n > 3 else n) {
        ok(v) => "fine" + str(v)
        err(Gone e) => e.name + "/" + g.name
        err(e) => e
    }
    return text + "/" + g.name
}
print(work(read_int(stdin)))
""")
        self.outputs({1: "fine1/keep1\n", 7: "keep7/keep7/keep7\n"})

    def test_nested_and_wide_text_fields(self):
        self.source("""struct Pos { int line; str file }
struct Nothing { }
struct Bad { bool a; Pos at; utf16 why; unsigned char z; Nothing gap; Pos end; float weight }
int err(Bad | OutOfMemory | InvalidEncoding) panic(IntegerOverflow) parse(int n) {
    if n > 3 {
        err(Bad(true, Pos(n, "f" + str(n)), utf16("né" + str(n)), 9, Nothing(), Pos(n + 1, "lit"), 0.5))
    }
    return n
}
n = read_int(stdin)
match parse(n) {
    ok(v) => print(v)
    err(Bad b) => print(b.a, b.at.line, b.at.file, b.why, b.why.len(), b.z, b.end.line, b.end.file, b.weight)
    err(e) => print(e)
}
""")
        self.outputs({1: "1\n", 7: "true 7 f7 né7 3 9 8 lit 0.5\n"})

    def test_panics_and_generic_payloads(self):
        self.source("""struct Missing { str key; int at }
struct Taken { int key; int at }
struct Broken { str what }
refuse(e, int n) {
    if n > 3 { err(e) }
    return n
}
int err(OutOfMemory) panic(Broken) check(int n) {
    if n > 3 { panic(Broken("n=" + str(n))) }
    return n
}
n = read_int(stdin)
key = "k" + str(n)
print(match refuse(Missing(key, n), n) { ok(v) => str(v) err(m) => m.key })
print(match refuse(Taken(n, n), n) { ok(v) => v err(m) => m.key * 2 })
print(match check(n) { ok(v) => str(v) panic(Broken b) => b.what err(e) => e })
""")
        self.outputs({1: "1\n1\n1\n", 7: "k7\n14\nn=7\n"})

    def test_mutual_recursion_passes_the_same_text_up(self):
        self.source("""struct Odd { str at; int depth }
int err(Odd | OutOfMemory) panic(IntegerOverflow | StackOverflow) even(int n, int depth) {
    if n == 0 { return depth }
    return odd(n - 1, depth + 1)
}
int err(OutOfMemory | Odd) panic(IntegerOverflow | StackOverflow) odd(int n, int depth) {
    if n == 0 { err(Odd("depth " + str(depth), depth)) }
    return even(n - 1, depth + 1)
}
n = read_int(stdin)
match even(n, 0) {
    ok(v) => print("even", v)
    err(Odd o) => print(o.at, o.depth)
    err(e) => print(e)
}
""")
        self.outputs({8: "even 8\n", 9: "depth 9 9\n"})

    def test_uncaught_failure_reports_its_fields(self):
        self.source("""struct Part { str a; int n; str b; bool f }
struct Wide { Part x; Part y; str _token; tainted str input; str last }
int err(Wide | OutOfMemory) check(int n, tainted str line) {
    if n > 3 {
        p = Part("a" + str(n), n, "lit", true)
        err(Wide(p, Part("q", 2, "z" + str(n), false), "secret", line, "end" + str(n)))
    }
    return n
}
n = read_int(stdin)
print(check(n, "line" + str(n)))
""")
        self.uncaught(7, "err at line 6: Wide {x.a=a7, x.n=7, x.b=lit, x.f=true, y.a=q, y.n=2, y.b=z7, y.f=false, "
                         "last=end7}\n")
        self.source("""struct Odd { utf16 text; str plain }
int err(Odd | OutOfMemory | InvalidEncoding) check(int n) {
    if n > 3 { err(Odd(utf16("né" + str(n)), "p" + str(n))) }
    return n
}
print(check(read_int(stdin)))
""")
        self.uncaught(7, "err at line 3: Odd {text=né7, plain=p7}\n")
        self.source("""struct Gone { str name }
int err(Gone) check(int n) {
    if n > 3 { err(Gone("one word")) }
    return n
}
print(check(read_int(stdin)))
""")
        self.uncaught(7, "err at line 3: Gone {name=one word}\n")

    def test_uncaught_failure_of_unbounded_recursion(self):
        source = """struct Deep { int n; str text }
noinline int err panic down(int n) {
    if n == 0 { return err(Deep(n, "bottom")) }
    if n == -7 { return n }
    return down(n - 1) + 1
}
"""
        self.source(source + "print(down(read_int(stdin)))\n")
        for depth in (0, 5, 500):
            self.uncaught(depth, "err at line 3: Deep {n=0, text=bottom}\n")
        self.uncaught(100000000, "panic at line 5: StackOverflow\n")
        self.outputs({-3: "-3\n"})
        self.source(source + """test "typed" { assert down(500) == 1 }
test "deep" { assert down(100000000) == 1 }
test "plain" { assert down(-3) == -3 }
""")
        result = self.command("test", status=1)
        self.assertEqual(result.stdout, b"FAIL typed\nFAIL deep\nPASS plain\n")
        self.assertEqual(result.stderr, b"err at line 3: Deep {n=0, text=bottom}\npanic at line 5: StackOverflow\n")

    def test_stored_text_must_be_whole(self):
        source = """struct Gone { str name }
int err(Gone | OutOfMemory) panic(OutOfBounds) check(str s, int n) {
    if n > 3 { err(Gone(TEXT)) }
    return n
}
n = read_int(stdin)
print(match check("name" + str(n), n) { ok(v) => str(v) err(Gone g) => g.name err(e) => e })
"""
        self.reject(source.replace("TEXT", "s[1:]"), "use copy(view)")
        self.source(source.replace("TEXT", "copy(s[1:])"))
        self.outputs({1: "1\n", 7: "ame7\n"})

    def test_text_position_limit(self):
        def program(before):
            fields = "".join(f"long long a{j}; " for j in range(before))
            values = "".join("1, " for _ in range(before))
            return (f"struct Deep {{ {fields}str name }}\n"
                    "int err(Deep) check(Deep d, int n) {\n    if n > 3 { err(d) }\n    return n\n}\n"
                    f'n = read_int(stdin)\nprint(match check(Deep({values}"x" + str(n)), n) '
                    "{ ok(v) => str(v) err(Deep d) => d.name })\n")
        self.source(program(47))
        self.outputs({1: "1\n", 7: "x7\n"})
        self.reject(program(48), "text or a list in failure 'Deep' lies past its first 384 bytes, move it to the front")
