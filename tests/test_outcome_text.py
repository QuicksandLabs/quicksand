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



    def test_every_kind_of_text_becomes_an_independent_payload(self):
        # The row is overwritten while the caught field is live. Make the
        # independent text copy explicit in the failure branch.
        source = """struct Row { int n; str[16] name }
struct Gone { str name; int n }
noinline int err(Gone | OutOfMemory) look(str name, int n) {
    if n > 3 { err(Gone(copy(name), n)) }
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
"""
        self.source(source)
        self.outputs({2: "ok 2\n2\n2\n2\n3\n", 7: "beta 7 other\na,b,c\n<7>\n[7]\nOutOfBounds11\n"})
        self.command("build", "--require-algebraic-result")
        self.identical_builds()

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

    def test_payload_does_not_share_later_edits(self):
        source = """struct Gone { str name; int n }
int err(Gone) look(Gone g) {
    if g.n > 3 { err(g) }
    return g.n
}
n = read_int(stdin)
g = Gone("name" + str(n), n)
match look(copy(g)) {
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
"""
        self.source(source)
        self.outputs({1: "ok 1\nname1\n", 7: "name7 name7!\nname7 name7? name7!\nname7!\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_unique_clone_native_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.identical_builds()
        # Changing the original while its borrowed outcome is live may
        # not silently create an independent copy.
        self.source(source.replace("look(copy(g))", "look(g)"))
        self.command("build", status=1)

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
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

    def test_text_after_large_scalar_prefix(self):
        def program(before):
            fields = "".join(f"long long a{j}; " for j in range(before))
            values = "".join("1, " for _ in range(before))
            return (f"struct Deep {{ {fields}str name }}\n"
                    "int err(Deep) check(Deep d, int n) {\n    if n > 3 { err(d) }\n    return n\n}\n"
                    f'n = read_int(stdin)\nprint(match check(Deep({values}"x" + str(n)), n) '
                    "{ ok(v) => str(v) err(Deep d) => d.name })\n")
        self.source(program(47))
        self.outputs({1: "1\n", 7: "x7\n"})
        for before in (48, 60):
            self.source(program(before))
            self.outputs({1: "1\n", 7: "x7\n"})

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
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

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
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_move_whole_text:", listing)
        self.identical_builds()

    def test_text_join_single_consumer_keeps_coverage_at_source_site(self):
        self.source("""struct Gone { str name }
int err(Gone | OutOfMemory) check(int n) {
    if n > 3 { err(Gone("x" + str(n))) }
    return n
}
show(int n) {
    print(match check(n) { ok(v) => str(v) err(Gone g) => g.name err(e) => e })
}
test "all" {
    show(1)
    show(7)
}
""")
        self.assertIn(b"show: algebraic result void", self.command("lower", "--require-algebraic-result", "--inference-all").stdout)
        self.assertEqual(self.command("test").stdout, b"1\nx7\nPASS all\n")
        report = self.command("cover").stdout
        self.assertEqual(report.count(b"main.q:7:10 show(int) check ok 2 exercised"), 2)
        self.assertNotIn(b"main.q:7:10 show(int) check ok 1 exercised", report)

    def test_dynamic_repeat_is_a_native_owned_outcome_even_at_unit_count(self):
        self.source("""struct Bad { str why }
int err(Bad | OutOfMemory) check(int n) {
    err(Bad("ab" * n))
}
n=read_int(stdin)
match check(n) {
    ok(v)=>print(v)
    err(Bad b)=>print(b.why, b.why.len())
    err(e)=>print(e)
}
""")
        self.outputs({-1: " 0\n", 0: " 0\n", 1: "ab 2\n", 2: "abab 4\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_unique_repeat_native:", listing)
        self.assertNotIn(b"\nrt_text_repeat:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.identical_builds()

    def test_failure_caught_in_its_own_function(self):
        source = """struct Gone { str name; int n }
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
"""
        self.source(source)
        self.outputs({1: "fine1/keep1\n", 7: "keep7/keep7/keep7\n"})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_unique_join_whole:", listing)
        self.assertNotIn(b"\nrt_native_outcome_take_text:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

        self.source(source.replace("print(work(read_int(stdin)))", """int err panic run(int n) heap(65536) {
    total=0
    for i in 0..n {
        answer=work(i%10)
        total+=answer.len()
    }
    return total
}
print(run(read_int(stdin)))"""))
        self.outputs({10000: "146011\n"})
        self.source(source.replace("print(work(read_int(stdin)))", """test "all" {
    print(work(1))
    print(work(7))
}"""))
        self.assertEqual(self.command("test").stdout, b"fine1/keep1\nkeep7/keep7/keep7\nPASS all\n")
        coverage = self.command("cover").stdout
        self.assertIn(b"fine1/keep1\nkeep7/keep7/keep7\nPASS all\n", coverage)
        self.assertIn(b"work(int) check ok 2 exercised", coverage)
        self.assertNotIn(b"main.q:9:23 work(int) check ok 1 exercised", coverage)

    def test_local_caught_wide_text_keeps_the_source_owner(self):
        self.source("""struct Gone { utf16 name; int n }
work(int n) {
    g = Gone(utf16("né" + str(n)), n)
    text = match (err(g) if n > 3 else n) {
        ok(v) => utf16("fine" + str(v))
        err(Gone e) => e.name + utf16("/") + g.name
        err(_) => utf16("bad")
    }
    return text + utf16("/") + g.name
}
print(work(read_int(stdin)))
""")
        self.outputs({1: "fine1/né1\n", 7: "né7/né7/né7\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_unique_join_whole16:", listing)
        self.assertNotIn(b"\nrt_native_outcome_take_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

    def test_failure_carries_literal_heap_and_parameter_text(self):
        source = """dataclass FileNotFound { str path; int code }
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
"""
        self.source(source)
        self.outputs({0: "ok 0\n", 1: "config.txt 1 10 file1\n", 2: "dir/file2 2 9 file2\n",
                      3: "file3 3 5 file3\n", 4: " 4 0 file4\n"})
        self.identical_builds()

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_outcome_take_text:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        # The literal and borrowed parameter use the same static
        # diagnostic alternative; the concatenation moves an owner.
        cases = ("ok 0\nconfig.txt 1 10 file1\ndir/file2 2 9 file2\nfile3 3 5 file3\n 4 0 file4\nPASS all\n").encode()
        calls = source.replace("n = read_int(stdin)\n", "show(int n) {\n") + "}\ntest \"all\" {\n    show(0)\n    show(1)\n    show(2)\n    show(3)\n    show(4)\n}\n"
        self.source(calls)
        self.assertEqual(self.command("test").stdout, cases)
        self.assertIn(cases, self.command("cover").stdout)

        changed = source.replace('name = "file" + str(n)', 'name = copy("file" + str(n))')
        changed = changed.replace('err(FileNotFound e) => print(e.path, e.code, e.path.len(), name)',
                                  "err(FileNotFound e) => { name[0] = 'X'\n        print(e.path, e.code, e.path.len(), name) }")
        self.source(changed)
        self.command("build", status=1)
        self.source(changed.replace("load(name, n)", "load(copy(name), n)"))
        self.outputs({3: "file3 3 5 Xile3\n"})
        loop = source.split("n = read_int(stdin)", 1)[0] + """int err panic run(int n) heap(65536) {
    total=0
    for k in 0..n {
        v=k%5
        name="file"+str(v)
        match load(name,v) {
            ok(x)=>total+=x+name.len()
            err(FileNotFound e)=>total+=e.path.len()+e.code+name.len()
            err(_)=>total-=1000
        }
    }
    return total
}
print(run(read_int(stdin)))
"""
        self.source(loop)
        self.outputs({10000: "118005\n"})

    def test_loop_slots_replace_earlier_payloads(self):
        source = """struct Gone { str name; int at }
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
"""
        self.source(source)
        self.outputs({-1: "0 none\n", 0: "0 item 0\n", 7: "919 item 6\n"})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_move_unique_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()
        self.source(source.replace("n = read_int(stdin)", "show(int n) {").replace(
            "print(total, last)\n", "print(total, last)\n}\ntest \"all\" {\n    show(-1)\n    show(0)\n    show(7)\n}\n"))
        expected = b"0 none\n0 item 0\n919 item 6\nPASS all\n"
        self.assertEqual(self.command("test").stdout, expected)
        self.assertIn(expected, self.command("cover").stdout)

        # Assigning back to a literal must discard an old dynamic owner
        # on that control-flow edge, not introduce a runtime owner bit.
        reset = source.replace("    }\n}\nprint(total, last)", '    }\n    if i % 4 == 2 { last = "reset" }\n}\nprint(total, last)')
        self.source(reset)
        self.outputs({-1: "0 none\n", 0: "0 item 0\n", 2: "3 reset\n", 3: "303 item 3\n", 7: "919 reset\n"})
        self.identical_builds()
        self.source(reset.replace("n = read_int(stdin)", "int err panic run(int n) heap(65536) {").replace(
            "total += v", "total += 1").replace("total += g.at * 100", "total += 1").replace(
            "print(total, last)", "return total + last.len()\n}\nprint(run(read_int(stdin)))"))
        self.outputs({60000: "60011\n"})

    def test_independent_mixed_text_loop_lanes_and_join_packet(self):
        source = """struct Bad { str why }
int err(Bad | OutOfMemory) fail_if(int n) {
    if n % 3 == 0 { return err(Bad(f"first{n}")) }
    return n
}
str err mixed(int n) heap(65536) {
    x="a"
    y="b"
    for i in 0..n {
        match fail_if(i) {
            ok(v)=> { if v%4==1 { x=f"x{v}" } }
            err(Bad b)=>x=b.why
            err(_)=> x="failed"
        }
        if i%2==0 { y=f"y{i}" } else { y="b" }
        if i%5==0 { x="a" }
    }
    return x+" "+y
}
print(mixed(read_int(stdin)))
"""
        self.source(source)
        self.outputs({-1: "a b\n", 0: "a y0\n", 3: "first3 b\n", 7: "first6 b\n", 60000: "a y60000\n"})
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_move_unique_whole_text:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.identical_builds()
        self.source(source.split("print(mixed(read_int(stdin)))")[0] + """test "all" {
    assert mixed(-1) == "a b"
    assert mixed(0) == "a y0"
    assert mixed(3) == "first3 b"
    assert mixed(7) == "first6 b"
}
""")
        self.assertIn(b"PASS all", self.command("test").stdout)
        self.assertIn(b"PASS all", self.command("cover").stdout)


    def test_caught_static_reason_becomes_nominal_header(self):
        source = """struct Bad { str why; int at }
noinline get(int n) {
    if n < 0 { panic("fixed panic") }
    xs=[1,2,3]
    return xs[n]
}
noinline probe(int n) {
    if n == 9 { err(Bad(f"dynamic {n}",n)) }
    match get(n) {
        ok(v)=>return v
        panic(p)=>err(Bad(p,n))
    }
}
noinline relay(int n) { return probe(n) }
n=read_int(stdin)
match relay(n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.why,b.at)
    err(e)=>print(e)
}
"""
        self.source(source)
        self.outputs({-1:"fixed panic -1\n", 0:"ok 1\n", 7:"OutOfBounds 7\n", 9:"dynamic 9 9\n"})
        listing = self.command("build", "--asm").stdout
        self.assertIn(b"\nrt_catch_native_static_header:", listing)
        self.assertIn(b"\nrt_native_outcome_take_text:", listing)
        self.assertNotIn(b"\nrt_copy_whole_text:", listing)
        self.command("build", "--require-algebraic-result")
        self.identical_builds()
        self.source(source.split("n=read_int(stdin)")[0] + """test "all" {
    match relay(-1) { err(Bad b)=>assert b.why=="fixed panic" err(_)=>assert false ok(_)=>assert false }
    match relay(7) { err(Bad b)=>assert b.why=="OutOfBounds" err(_)=>assert false ok(_)=>assert false }
    match relay(9) { err(Bad b)=>assert b.why=="dynamic 9" err(_)=>assert false ok(_)=>assert false }
}
""")
        self.assertIn(b"PASS all", self.command("test").stdout)
        self.assertIn(b"PASS all", self.command("cover").stdout)


    def test_escaping_fixed_text_uses_native_capacity_and_bounds(self):
        source = """struct Bad { utf16 name; int at }
noinline int err(Bad | OutOfMemory | InvalidEncoding) panic(OutOfBounds) fixed(int n) {
    utf16[8] name=utf16(f"né{n}")
    if n>3 { err(Bad(name,n)) }
    return n
}
n=read_int(stdin)
match fixed(n) {
    ok(v)=>print("ok",v)
    err(Bad b)=>print(b.name,b.name.len(),b.at)
    err(e)=>print(e)
    panic(p)=>print(p)
}
"""
        self.source(source)
        self.outputs({2:"ok 2\n",7:"né7 3 7\n",123456789:"OutOfBounds\n"})
        listing=self.command("build","--asm").stdout
        self.assertIn(b"\nrt_unique_fixed_text:",listing)
        self.assertNotIn(b"\nrt_array:",listing)
        self.assertNotIn(b"\nrt_copy:",listing)
        self.command("build","--require-algebraic-result")
        self.identical_builds()
