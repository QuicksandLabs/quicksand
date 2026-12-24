import itertools
import math
import random

from support import CompilerCase


LOST_UPDATE = """
atomic int counter
worker() {
    old = counter.load(relaxed)
    counter.store(old + 1, relaxed)
}
test "counter" {
    thread.scope { thread.start(worker); thread.start(worker) }
    assert counter.load() == 2
}
"""

LAST_WRITER = """
atomic int a
write(int x) { a.store(x) }
test "order" {
    thread.scope { thread.start(write, 1); thread.start(write, 2) }
    assert a.load() == 2
}
"""

BUFFERING = """
atomic int a
atomic int b
left() {
    a.store(1, release)
    return b.load(acquire)
}
main() {
    t = thread.start(left)
    b.store(1, release)
    y = a.load(acquire)
    assert y + join(t) > 0
}
"""


class Interleave(CompilerCase):
    def check(self, source, *options, limit=1000, status=0):
        self.source(source)
        result = self.command("check", "--interleave", str(limit), *options, status=status)
        self.assertFalse((self.work / "main").exists())
        return result

    def exhaustive(self, source, *options, count=None):
        out = self.check(source, *options).stdout
        self.assertIn(b"x86-64 TSO, search exhausted", out)
        if count is not None:
            self.assertIn(f": {count} schedule".encode(), out)
        return out

    def test_only_check_accepts_a_positive_bound(self):
        self.source(BUFFERING)
        for value in ("", "0", "-1", "+1", "1x", "1000001", "9" * 80):
            with self.subTest(value=value):
                result = self.command("check", "--interleave", value, status=1)
                self.assertIn(b"schedule limit", result.stderr)
        for flags in (["--interleave"], ["--interleave="], ["--interleave=1", "--interleave=2"],
                      ["--patch", "--interleave=1"]):
            with self.subTest(flags=flags):
                self.assertIn(b"--interleave", self.command("check", *flags, status=1).stderr)
        for cmd in ("build", "run", "test", "lint"):
            with self.subTest(cmd=cmd):
                self.command(cmd, "--interleave=2", status=1)

    def test_no_vacuous_success(self):
        for source in ("print(1)", "atomic int n\nread() { return n.load() }", 'test "ok" { assert true }'):
            with self.subTest(source=source):
                self.assertIn(b"no main or test", self.check(source, status=1).stderr)

    def test_old_check_cannot_mask_a_failure(self):
        self.source(LOST_UPDATE)
        self.command("check")
        self.command("check")
        result = self.command("check", "--interleave=1", status=1)
        self.assertIn(b"AssertionFailed", result.stderr)
        self.assertIn(b"thread 1 load 0x0", result.stderr)
        self.assertIn(b"thread 2 load 0x0", result.stderr)
        self.assertIn(b"thread 0 load 0x1", result.stderr)
        self.command("check")

    def test_schedule_limit_and_deterministic_replay(self):
        first = self.check(LAST_WRITER, limit=1)
        self.assertIn(b"limit reached, search incomplete", first.stdout)
        failure = self.check(LAST_WRITER, "-j1", limit=2, status=1)
        self.assertIn(b"schedule 2: AssertionFailed", failure.stderr)
        self.assertIn(b"thread 2 store 0x2", failure.stderr)
        for jobs in ("-j2", "-j8"):
            again = self.check(LAST_WRITER, jobs, "--no-cache", limit=1000, status=1)
            self.assertEqual(again.stderr, failure.stderr)
        self.assertFalse((self.work / "cache").exists())

    def test_atomic_increment_has_no_lost_updates(self):
        source = LOST_UPDATE.replace("old = counter.load(relaxed)\n    counter.store(old + 1, relaxed)",
                                     "_ = counter.fetch_add(1, relaxed)")
        self.exhaustive(source, count=2)
        self.command("test")

    def test_main_and_test_globals_start_fresh(self):
        out = self.exhaustive("""
atomic int count = 9
test "first" { assert count.add(1) == 10 }
test "second" { assert count.sub(1) == 8 }
test "ordinary" { assert false }
assert count.load() == 9
print("not executed")
""")
        for name in (b"main", b"first", b"second"):
            self.assertIn(name + b": 1 schedule explored", out)
        self.assertNotIn(b"ordinary", out)
        self.assertNotIn(b"not executed", out)

    def test_store_buffering_allowed_with_release_acquire(self):
        for target in ("v1", "v3", "v4"):
            with self.subTest(target=target):
                fail = self.check(BUFFERING, "--target=" + target, status=1)
                self.assertIn(b"AssertionFailed", fail.stderr)
                self.assertEqual(fail.stderr.count(b"load 0x0"), 2)
                self.assertIn(b"publish", fail.stderr)

    def test_locked_stores_prevent_store_buffering(self):
        self.exhaustive(BUFFERING.replace(", release", "").replace("acquire", ""), count=6)

    def test_locked_rmw_flushes_the_buffer(self):
        for action in ("_ = fence.swap(1, relaxed)", "_ = fence.fetch_add(1, relaxed)",
                       "_ = fence.cas(7, 1, relaxed)", "fence.store(1)"):
            with self.subTest(action=action):
                source = "atomic wrap int fence\n" + BUFFERING.replace(", release)", ", release)\n    " + action)
                self.exhaustive(source)

    def test_fifo_and_acquire_visibility(self):
        self.exhaustive("""
atomic bool ready
atomic int payload
put() { payload.store(42, relaxed); ready.store(true, release) }
test "publish" {
    t = thread.start(put)
    if ready.load(acquire) { assert payload.load(relaxed) == 42 }
    _ = join(t)
    assert payload.load() == 42
}
""")

    def test_latest_pending_write_is_forwarded(self):
        self.exhaustive("""
atomic int n
test "forward" {
    n.store(11, relaxed)
    n.store(22, release)
    assert n.load(acquire) == 22
    assert n.load() == 22
}
""")

    def test_stack_slot_reuse_never_resurrects_an_old_store(self):
        for store in ("n.store(42, relaxed)", "store(&n)"):
            with self.subTest(store=store):
                self.exhaustive("""
store(atomic int *p) { p->store(42, relaxed) }
test "reuse" {
    for i in 1..3 {
        atomic int n = i
        assert n.load() == i
        STORE
        assert n.load() == 42
    }
}
""".replace("STORE", store))

    def test_borrowed_stack_cell_in_multiple_workers(self):
        source = """
worker(atomic int *p, int amount) { return p->fetch_add(amount, relaxed) }
test "borrow" {
    atomic int n = 17
    thread.scope {
        thread.start(worker, &n, 1)
        thread.start(worker, &n, 2)
        thread.start(worker, &n, 4)
    }
    assert n.load() == 24
}
"""
        self.exhaustive(source, count=math.factorial(3))
        self.command("test")

    def test_worker_handle_and_atomic_reference_across_calls(self):
        self.exhaustive("""
atomic int n
increment(atomic int *v) { return v->add(1) }
begin() { return thread.start(increment, &n) }
test "global" {
    t = begin()
    _ = increment(&n)
    assert join(t) > 0
    assert n.load() == 2
}
""", count=2)

    def test_await_borrowed_cell(self):
        for threads in (1, 3):
            with self.subTest(threads=threads):
                source = """
worker(atomic int *p) { return p->add(2) }
test "await" (sched=Scheduler(threads=N)) {
    atomic int n = 10
    t = spawn worker(&n)
    BEFORE
    assert (await t) == 12
    assert n.load() == 12
}
""".replace("threads=N", f"threads={threads}")
                source = source.replace("BEFORE", "assert n.load() == 10" if threads == 1 else "")
                self.exhaustive(source)
                self.command("test")

    def test_a_caught_failure_waits_for_the_scope_it_leaves(self):
        stop = """
class Stop {
    handle {
        Check(v), k => {
            if (v > 90) { return }
            k(v * 2)
        }
    }
}
atomic int n = 0
"""
        threads = stop + """
worker(int d) { _ = n.add(d) }
int err panic step(int i) {
    let d = perform Check(i)
    thread.scope {
        thread.start(worker, 1)
        thread.start(worker, 2)
        if d == 4 { err("early") }
    }
    return d
}
test "threads" {
    apply (stop = Stop()) {
        match step(2) { ok(_) => { assert false } err(_) => { assert n.load() == 3 } panic(_) => { assert false } }
        match step(3) { ok(v) => { assert v == 6 } err(_) => { assert false } panic(_) => { assert false } }
    }
    assert n.load() == 6
}
"""
        borrowed = stop + """
worker(atomic int *p, int d) { _ = p->add(d) }
int err panic step(int i) {
    let d = perform Check(i)
    atomic int own = 0
    thread.scope {
        thread.start(worker, &own, 1)
        thread.start(worker, &own, 2)
        if d == 4 { err("early") }
    }
    assert own.load() == 3
    return d
}
test "borrowed" {
    int total = 0
    apply (stop = Stop()) {
        for i in 1..3 { match step(i) { ok(v) => { total += v } err(_) => { total += 100 } panic(_) => { total = -1 } } }
    }
    assert total == 108
    assert n.load() == 0
}
"""
        panics = stop + """
worker(int d) {
    if d == 7 { panic("seven") }
    return n.add(d)
}
noinline int err panic helper(int c, int d) {
    let t = spawn worker(d)
    if c == 4 { err("early") }
    return await t
}
int err panic task(int i, int d) {
    let c = perform Check(i)
    apply (sched = Scheduler(threads = 2)) { _ = helper(c, d) }
    return c
}
int err panic thread_step(int i, int d) {
    let c = perform Check(i)
    thread.scope {
        thread.start(worker, d)
        if c == 4 { err("early") }
    }
    return c
}
test "panics" {
    apply (stop = Stop()) {
        match task(2, 5) { ok(_) => { assert false } err(e) => { assert e == "early" } panic(_) => { assert false } }
        assert n.load() == 5
        match task(2, 7) { ok(_) => { assert false } err(_) => { assert false } panic(p) => { assert p == "seven" } }
        match task(3, 7) { ok(_) => { assert false } err(_) => { assert false } panic(p) => { assert p == "seven" } }
        match thread_step(2, 7) { ok(_) => { assert false } err(e) => { assert e == "early" } panic(_) => { assert false } }
        match thread_step(3, 7) { ok(_) => { assert false } err(e) => { assert e == "Panicked" } panic(_) => { assert false } }
    }
    assert n.load() == 5
}
"""
        for source, count in ((threads, 4), (borrowed, 8), (panics, 1)):
            with self.subTest(count=count):
                self.exhaustive(source, count=count)
                self.command("test")

    def test_a_caught_failure_restores_the_outer_scheduler(self):
        result = self.check("""
class Stop {
    handle {
        Check(v), k => {
            if (v > 90) { return }
            k(v * 2)
        }
    }
}
atomic int n = 0
bump(int d) {
    let seen = n.load()
    n.store(seen + d)
}
noinline pair() {
    let first = spawn bump(0)
    let second = spawn bump(0)
    _ = await first
    _ = await second
}
int err panic step(int i) {
    let d = perform Check(i)
    apply (sched = Scheduler(threads = 1)) {
        pair()
        if d == 4 { err("early") }
    }
    return d
}
test "lost update" {
    apply (stop = Stop()) {
        apply (sched = Scheduler(threads = 2)) {
            match step(2) { ok(_) => { assert false } err(_) => {} panic(_) => { assert false } }
            let a = spawn bump(1)
            let b = spawn bump(1)
            _ = await a
            _ = await b
        }
    }
    assert n.load() == 2
}
""", status=1)
        self.assertIn(b"AssertionFailed", result.stderr)

    def test_dynamic_loops_and_breaks(self):
        self.exhaustive("""
atomic int n = 4
worker(int x) {
    for i in 1..x {
        if i == 3 { break }
        _ = n.add(i)
    }
}
test "sum" {
    t = thread.start(worker, 3)
    worker(4)
    _ = join(t)
    long long result = n.load()
    assert result == 10
}
""", count=6)

    def test_checked_and_wrapping_all_widths_match_native(self):
        cases = []
        for signed, bits in itertools.product((True, False), (8, 16, 32, 64)):
            high = (1 << (bits - signed)) - 1
            low = -(1 << (bits - 1)) if signed else 0
            name = ("int" if signed else "uint") + str(bits)
            cases.append(f"""
test "{name}" {{
    atomic {name} checked = {high}
    match checked.add(1) {{ panic(e) => assert e == "IntegerOverflow" }}
    assert checked.load() == {high}
    assert checked.cas({high}, {low})
    match checked.fetch_sub(1) {{ panic(e) => assert e == "IntegerOverflow" }}
    assert checked.load() == {low}
    assert !checked.cas({high}, {low})
    assert checked.swap(1) == {low}
    atomic wrap {name} wrapped = {high}
    assert wrapped.fetch_add(1) == {high}
    assert wrapped.load() == {low}
    assert wrapped.sub(1) == {high}
    assert wrapped.fetch_sub(1) == {high}
    assert wrapped.add(1) == {high}
}}
""")
        out = self.exhaustive("\n".join(cases))
        self.assertEqual(out.count(b"search exhausted"), len(cases))
        self.command("test")

    def test_fault_only_happens_on_overflowing_schedule(self):
        failure = self.check("""
atomic int8 x = 127
less() { _ = x.sub(1) }
more() { _ = x.add(1) }
test "bound" { thread.scope { thread.start(less); thread.start(more) } }
""", status=1)
        self.assertIn(b"schedule 2: Panicked", failure.stderr)
        self.assertIn(b"thread 2 overflow 0x7f", failure.stderr)

    def test_caught_worker_panic(self):
        self.exhaustive("""
atomic int n
fail() { assert n.load() == 2 }
test "child" {
    match join(thread.start(fail)) { err(e) => assert e == "Panicked" }
}
""")

    def test_integer_intrinsics_agree_with_native_profiles(self):
        source = """
atomic int n=48
test "bits" {
    i=n.load()
    assert popcount(i)==2 && tzcnt(i)==4 && lzcnt(i)==26
    assert gcd(i,18)==6
    assert isqrt(i)==6
    assert ilog2(i)==5
    assert saturating_add(i,2147483647)==2147483647
    assert checked_sub(i,12)==36
    assert select(i==48, i, 0)==48
    assert wrapping_mul(i,4)==192
    assert abs(-i)==48
    assert pow_mod(i,2,5)==4
}
"""
        for cpu in ("v1", "v3"):
            with self.subTest(cpu=cpu):
                self.exhaustive(source, "--target=" + cpu)
                self.command("test", "--target=" + cpu)

    def test_explicit_failure(self):
        source = 'atomic int n\ntest "failure" { _ = n.load(); panic("specific failure") }'
        self.assertIn(b"specific failure", self.check(source, status=1).stderr)

    def test_unsupported_operations_never_count_as_success(self):
        self.assertIn(b"unsupported", self.check("""
atomic int n
test "input" { _ = n.load(); _ = read_line(stdin) }
""", status=1).stderr)

    def test_release_store_can_publish_during_an_acquire_spin(self):
        result = self.check("""
atomic bool done
worker() { done.store(true, release) }
test "spin" {
    t = thread.start(worker)
    while !done.load(acquire) {}
    _ = join(t)
    assert done.load()
}
""", limit=16)
        self.assertIn(b"16 schedules explored", result.stdout)
        self.assertIn(b"search incomplete", result.stdout)

    def test_unbounded_spin_stops_with_finite_trace(self):
        failure = self.check("atomic int n\nwhile n.load() == 0 { }", status=1)
        self.assertIn(b"search incomplete", failure.stderr)
        self.assertLess(len(failure.stderr), 1800)

    def test_bad_source_is_checked_before_exploration(self):
        fail = self.check("atomic int n\nn.store(3, acquire)", status=1)
        self.assertIn(b"invalid memory order", fail.stderr)
        self.assertNotIn(b"schedule 1", fail.stderr)

    def test_sim_scheduler_and_task_history(self):
        source = """
atomic int value
update() {
    v = value.load()
    value.store(v + 1)
    return v
}
sim "tasks" (runs=60, sched=Sim(threads=4, interleave=atomics)) {
    assert thread.available() == 4
    a = spawn update()
    b = spawn update()
    x = await a
    y = await b
    assert value.load() == x + y + 1
    if value.load() == 1 { event "lost" }
    if value.load() == 2 { event "serialized" }
}
"""
        self.exhaustive(source)
        broken = source.replace('event "lost"', 'panic("lost update")')
        failure = self.check(broken, status=1)
        self.assertIn(b"lost update", failure.stderr)
        self.assertIn(b"thread 2 load", failure.stderr)

    def test_sim_atomic_thread_entry_detects_tso_violation(self):
        source = BUFFERING.replace("main()", 'test "sync" (sched=Sim(threads=2, interleave=atomics))')
        failure = self.check(source, status=1)
        self.assertIn(b"AssertionFailed", failure.stderr)
        self.exhaustive(source.replace(", release", ""))

    def test_sim_atomic_borrow(self):
        self.exhaustive("""
worker(atomic int *p) { return p->add(1) }
test "borrow" (sched=Sim(threads=3, interleave=atomics)) {
    atomic int n = 4
    t = spawn worker(&n)
    assert (await t) == 5
    assert n.load() == 5
}
""")

    def test_compare_independent_small_program_enumeration(self):
        rng = random.Random(121242)
        patterns = [("ml", "ml"), ("sm", "ll"), ("mm", "ll"), ("lm", "ml"), ("ls", "sl")]
        for _ in range(19):
            patterns.append(tuple("".join(rng.choices("mls", k=2)) for _ in range(2)))
        for case, pair in enumerate(patterns):
            programs = []
            functions = []
            for actor, pattern in enumerate(pair):
                statements = ["int result = 0"]
                program = []
                for index, op in enumerate(pattern):
                    location = rng.randrange(2) if case else actor ^ index
                    program.append((op, location))
                    cell = ("x", "y")[location]
                    statements.append({"l": f"result = result * 2 + {cell}.load(relaxed)",
                                       "s": f"{cell}.store(1)", "m": f"{cell}.store(1, relaxed)"}[op])
                programs.append(program)
                body = "; ".join(statements + ["return result"])
                functions.append(f"w{actor}() {{ {body} }}")
            observed = list(outcomes(programs))
            allowed = sorted(set(observed))
            body = """
atomic int x
atomic int y
""" + "\n".join(functions) + """
test "differential" {
    a = thread.start(w0)
    b = thread.start(w1)
    code = 4 * join(a) + join(b)
    assert CONDITION
}
"""
            with self.subTest(programs=programs):
                condition = " || ".join(f"code == {k}" for k in allowed)
                self.exhaustive(body.replace("CONDITION", condition), count=len(observed))
                for k in allowed:
                    source = body.replace("CONDITION", f"code != {k}")
                    self.assertIn(b"AssertionFailed", self.check(source, status=1).stderr)


def outcomes(programs, registers=(0, 0), memory=0, buffers=((), ())):
    if not any(programs) and not any(buffers):
        yield 4 * registers[0] + registers[1]
        return
    for actor in range(2):
        queue = buffers[actor]
        if queue:
            pending = list(buffers)
            pending[actor] = queue[1:]
            yield from outcomes(programs, registers, memory | queue[0], pending)
        if not programs[actor]:
            continue
        (instruction, location), *tail = programs[actor]
        rest = list(programs)
        rest[actor] = tail
        bit = 1 << location
        if instruction == "l":
            values = list(registers)
            values[actor] = 2 * values[actor] + int(bool(memory & bit) or bit in queue)
            yield from outcomes(rest, values, memory, buffers)
        elif instruction == "m":
            pending = list(buffers)
            pending[actor] = queue + (bit,)
            yield from outcomes(rest, registers, memory, pending)
        elif not queue:
            yield from outcomes(rest, registers, memory | bit, buffers)
