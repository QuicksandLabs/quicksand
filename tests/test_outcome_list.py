from test_outcome_text import OutcomeCase


class OutcomeList(OutcomeCase):
    def test_list_built_in_a_loop(self):
        self.source("""struct Bad { list(int) seen; int at }
find(int n, int stop) {
    list(int) seen = []
    total = 0
    for i in 0..n {
        seen.append(i * i)
        total += seen[i]
        if total > stop { err(Bad(seen, i)) }
    }
    return total
}
n = read_int(stdin)
sum = 0
for k in 0..n {
    match find(k + 3, n * 2) {
        ok(v) => sum += v
        err(Bad b) => {
            for x in b.seen { sum += x }
            sum += b.at * 1000
        }
        err(e) => print(e)
        panic(p) => print(p)
    }
}
print(sum)
""")

        def expected(n):
            total = 0
            for k in range(n + 1):
                partial = 0
                for i in range(k + 4):
                    partial += i * i
                    if partial > n * 2:
                        partial += i * 1000
                        break
                total += partial
            return f"{total}\n"
        self.outputs({n: expected(n) for n in (0, 2, 7, 20)})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.identical_builds()

    def test_payload_does_not_share_later_edits(self):
        source = """struct Bad { list(int) at }
int err(Bad | OutOfMemory) check(list(int) xs, int n) {
    if n > 3 { err(Bad(xs)) }
    return n
}
n = read_int(stdin)
xs = [n, 2, 3]
xs.append(9)
match check(copy(xs), n) {
    ok(v) => print("ok", v)
    err(Bad b) => {
        edited = copy(b)
        edited.at.append(1)
        xs[1] = 50
        print(b.at, xs, edited.at)
    }
    err(e) => print(e)
}
xs.append(10)
print(xs)
"""
        self.source(source)
        self.outputs({2: "ok 2\n[2, 2, 3, 9, 10]\n",
                      7: "[7, 2, 3, 9] [7, 50, 3, 9] [7, 2, 3, 9, 1]\n[7, 50, 3, 9, 10]\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_packed:", listing)
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.identical_builds()
        self.source(source.replace("check(copy(xs), n)", "check(xs, n)"))
        self.command("build", status=1)

    def test_list_after_large_scalar_prefix(self):
        def program(before):
            fields = "".join(f"long long a{j}; " for j in range(before))
            values = "".join("1, " for _ in range(before))
            return (f"struct Deep {{ {fields}list(int) xs }}\n"
                    "int err(Deep) check(Deep d, int n) {\n    if n > 3 { err(d) }\n    return n\n}\n"
                    f'n = read_int(stdin)\nprint(match check(Deep({values}[n, 2]), n) '
                    "{ ok(v) => [v] err(Deep d) => d.xs })\n")
        self.source(program(47))
        self.outputs({1: "[1]\n", 7: "[7, 2]\n"})
        for before in (48, 60):
            self.source(program(before))
            self.outputs({1: "[1]\n", 7: "[7, 2]\n"})

    def test_taken_list_keeps_owner_until_frame_entry_succeeds(self):
        source = """struct Bad { list(int) at; int n }
noinline int err(Bad | OutOfMemory) panic check(list(int) xs,int n) stack(64) {
    if n>0 { return err(Bad(xs,n)) }
    return n
}
int err panic run(int value) heap(32768) {
    xs=[value,2,3]
    total=0
    for n in 0..2000 {
        match check(copy(xs),n) {
            ok(v)=>total+=v
            err(Bad b)=>total+=b.at.len()
            err(_)=>total+=100
            panic(_)=>total+=xs.len()
        }
    }
    print(total,xs)
    return 0
}
print(run(read_int(stdin)))
"""
        self.source(source)
        self.outputs({9: "6003 [9, 2, 3]\n0\n"})
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_packed:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.identical_builds()
        self.source(source.replace(" stack(64)", ""))
        self.outputs({9: "6000 [9, 2, 3]\n0\n"})
        self.identical_builds()

    def test_copy_without_memory_reports_exhaustion_and_leaks_nothing(self):
        self.source("""struct Bad { list(int) a; list(int) b; str why }
int err(Bad | OutOfMemory) panic(OutOfBounds) check(list(int) xs, list(int) ys, int n) heap(4096) {
    if n > 3 { err(Bad(copy(xs[1:]), copy(ys[1:]), "copied")) }
    return n
}
n = read_int(stdin)
list(int) small = [n, 2, 3]
list(int) large = [n]
for i in 1..5000 { large.append(i) }
for round in 0..2 {
    match check(small, small, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.a, b.b, b.why)
        err(e) => print(e)
        panic(p) => print(p)
    }
    match check(small, large, n) {
        ok(v) => print("ok", v)
        err(Bad b) => print(b.a, b.b.len(), b.why)
        err(e) => print(e)
        panic(p) => print(p)
    }
}
""")
        self.outputs({1: "ok 1\nok 1\n" * 3, 7: "[2, 3] [2, 3] copied\nOutOfMemory\n" * 3})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_clone_unique_span:", listing)
        self.assertIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.assertNotIn(b"\nrt_clone:", listing)
        self.assertNotIn(b"\nrt_view_words:", listing)
        self.identical_builds()

    def test_unsupported_elements_are_rejected(self):
        for field in ("dict(str, int)", "set(int)", "list(str_view)", "str_view"):
            with self.subTest(field=field):
                self.reject(f"struct Bad {{ {field} held; int n }}\n"
                            "int err(Bad) check(Bad b) {\n    if b.n > 3 { err(b) }\n    return b.n\n}\n",
                            "typed outcome field has incompatible or unproven string lifetimes" if field == "str_view"
                            else "native outcome payload outside supported records on this target")

    def test_failure_caught_in_its_own_function(self):
        source = """struct Bad { list(int) seen; str s }
work(int n) {
    xs = [n, 2]
    text = "t" + str(n)
    b = Bad(xs, text)
    return match (err(b) if n > 3 else n) {
        ok(v) => v
        err(Bad c) => c.seen.len() + c.s.len() * 10 + xs[0] * 100 + b.seen[1] * 1000
        err(e) => -1
    }
}
print(work(read_int(stdin)))
"""
        self.source(source)
        self.outputs({1: "1\n", 7: "2722\n"})

        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"\nrt_drop_unique_packed:", listing)
        self.assertNotIn(b"\nrt_native_outcome_take_list:", listing)
        self.assertNotIn(b"\nrt_copy_packed:", listing)
        self.assertNotIn(b"\nrt_copy:", listing)
        self.identical_builds()

        self.source(source.replace("print(work(read_int(stdin)))", """test "all" {
    print(work(1))
    print(work(7))
}"""))
        self.assertEqual(self.command("test").stdout, b"1\n2722\nPASS all\n")
        self.assertIn(b"1\n2722\nPASS all\n", self.command("cover").stdout)

        # The last use of xs precedes the last use of b.seen in the
        # failure arm. A panic between them must release the same
        # deferred owner rather than leak it or create a hidden copy.
        panic_loop = source.replace("work(int n) {", "work(int n, int index) {").replace("b.seen[1]", "b.seen[index]")
        panic_loop = panic_loop.replace("print(work(read_int(stdin)))", """int err panic run(int n) heap(65536) {
    total=0
    for k in 0..n {
        match work(7,k%3) {
            ok(v)=>total+=v
            panic(_)=>total+=1
            err(_)=>total-=1000
        }
    }
    return total
}
print(run(read_int(stdin)))""")
        self.source(panic_loop)
        self.outputs({30000: "104457722\n"})
