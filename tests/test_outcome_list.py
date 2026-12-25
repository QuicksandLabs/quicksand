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
