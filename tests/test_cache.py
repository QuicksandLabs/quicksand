import concurrent.futures
import hashlib
import hmac
import os
import subprocess

from support import CompilerCase


SOURCE = """a(int x) { return x + 1 }
b(int x) { return a(x) }
main() { print(b(10)) }
"""


class CacheTests(CompilerCase):
    def setUp(self):
        super().setUp()
        self.cache = self.work / "cache" / "quicksand"
        self.key = self.work / "state" / "quicksand" / "cache-key"
        self.image = self.work / "main"
        self.source(SOURCE)

    def files(self):
        return sorted(self.cache.glob("qs-*.bin"))

    def test_string_access_through_cached_calls(self):
        template = """
edit(text) { %s return text }
forward(x) { return edit(x) }
relay(x) { return forward(x) }
main() {
    %s s = "a"
    print(relay(s), s)
}
"""
        for write, ty, expected in [
            ("", "str", "a a"),
            ("text[0] = 90;", "str", None),
            ("text[0] = 90;", "mutable(str)", "Z a"),
            ('text += "b";', "mutable(str)", None),
            ('text += "b";', "growable(str)", "ab a"),
            ("text[0] = 90;", "growable(str)", "Z a"),
        ]:
            with self.subTest(write=write, ty=ty):
                self.source(template % (write, ty))
                if expected is None:
                    error = self.command("check", "-j4", status=1).stderr
                    self.assertIn(b"requires a", error)
                    self.assertEqual(self.command("check", "--no-cache", "-j1", status=1).stderr, error)
                else:
                    self.assertEqual(self.command("run", "-j4").stdout, f"{expected}\n".encode())
                    cached = self.command("lower", "-j4").stdout
                    self.assertEqual(cached, self.command("lower", "-j1", "--no-cache").stdout)
                    if write:
                        needs = "growable" if "+=" in write else "mutable"
                        self.assertIn(f"relay({needs}(str) x)".encode(), cached)

    def test_mutating_void_owner_callee_requires_copy_on_cached_caller(self):
        template="""
noinline edit(list(int) xs) { %s print(xs) }
noinline relay(list(int) xs) { edit(xs) }
main() {
    values=[1,2]
    relay(%s)
    print(values)
}
"""
        self.source(template % ("","values"))
        self.assertEqual(self.command("run","-j4").stdout,b"[1, 2]\n[1, 2]\n")
        self.source(template % ("xs.append(9);","values"))
        cached=self.command("check","-j4",status=1).stderr
        cold=self.command("check","--no-cache","-j1",status=1).stderr
        self.assertIn(b"requires copy(argument)",cached)
        self.assertEqual(cached,cold)
        self.source(template % ("xs.append(9);","copy(values)"))
        self.assertEqual(self.command("run","-j4").stdout,b"[1, 2, 9]\n[1, 2]\n")
        self.assertEqual(self.command("run","--no-cache","-j1").stdout,b"[1, 2, 9]\n[1, 2]\n")

    def test_mutating_scalar_callee_requires_copy_on_cached_caller(self):
        template="""
noinline int err(OutOfMemory) edit(list(int) xs) { %s return xs.len() }
noinline int err(OutOfMemory) relay(list(int) xs) { return edit(xs) }
main() {
    values=[1,2]
    print(relay(%s),values)
}
"""
        self.source(template % ("","values"))
        self.assertEqual(self.command("run","-j4").stdout,b"2 [1, 2]\n")
        self.source(template % ("xs.append(9);","values"))
        cached=self.command("check","-j4",status=1).stderr
        self.assertIn(b"requires copy(argument)",cached)
        self.assertEqual(self.command("check","--no-cache","-j1",status=1).stderr,cached)
        self.source(template % ("xs.append(9);","copy(values)"))
        self.assertEqual(self.command("run","-j4").stdout,b"3 [1, 2]\n")
        self.assertEqual(self.command("run","--no-cache","-j1").stdout,b"3 [1, 2]\n")

    def test_mutating_worker_callee_requires_copy_on_cached_caller(self):
        templates=(
            """noinline int err(OutOfMemory) edit(list(int) xs) { %s return xs.len() }
main() {
    values=[1,2]
    t=thread.start(edit,%s)
    print(join(t),values)
}
""",
            """noinline int err(OutOfMemory) edit(list(int) xs) { %s return xs.len() }
main() {
    apply(sched=Scheduler()) {
        values=[1,2]
        t=spawn edit(%s)
        print(await t,values)
    }
}
""")
        for template in templates:
            self.source(template % ("","values"))
            self.assertEqual(self.command("run","-j4").stdout,b"2 [1, 2]\n")
            self.source(template % ("xs.append(9);","values"))
            cached=self.command("check","-j4",status=1).stderr
            self.assertIn(b"requires copy(argument)",cached)
            self.assertEqual(cached,self.command("check","--no-cache","-j1",status=1).stderr)
            self.source(template % ("xs.append(9);","copy(values)"))
            self.assertEqual(self.command("run","-j4").stdout,b"3 [1, 2]\n")
            self.assertEqual(self.command("run","--no-cache","-j1").stdout,b"3 [1, 2]\n")

    def test_persistent_record_owner_alias_check_survives_cache(self):
        template="""
struct Box { list(int) data }
noinline run(int n) {
    values=[n,n+1]
    b=Box(%s)
    b.data.append(9)
    print(values,b.data)
}
run(3)
"""
        self.source(template % "copy(values)")
        expected=b"[3, 4] [3, 4, 9]\n"
        self.assertEqual(self.command("run","-j4").stdout,expected)
        self.assertEqual(self.command("run","-j4").stdout,expected)
        self.source(template % "values")
        cached=self.command("check","-j4",status=1).stderr
        self.assertIn(b"cannot mutate a dynamic collection",cached)
        self.assertEqual(self.command("check","--no-cache","-j1",status=1).stderr,cached)
        self.source(template % "copy(values)")
        self.assertEqual(self.command("run","-j4").stdout,expected)

    def test_layout_invalidation_through_forwarders(self):
        for suffix, expected in [
            ("", "10 20 30 40"),
            ("[1:]", "20 30 40"),
            ("[:2]", "10 20"),
            ("[1:]", "20 30 40"),
            ("", "10 20 30 40"),
        ]:
            with self.subTest(view=suffix):
                self.source(f"""
produce() {{ return [10,20,30,40]{suffix} }}
mid() {{ return produce() }}
forward() {{ values = mid(); return values }}
main() {{
    values = forward()
    for item in values {{ print(item, end=" ") }}
    values.append(99)
    print(values[0], values[-1])
}}
""")
                self.command("build", "-j4")
                self.command("build", "-j1", "--no-cache", "-o", "fresh")
                self.assertEqual(self.image.read_bytes(), (self.work / "fresh").read_bytes())
                result = subprocess.check_output([self.image], timeout=5).decode()
                self.assertEqual(result, f"{expected} {expected.split()[0]} 99\n")

    def test_borrowed_return_abi_changes_in_callee_invalidate_forwarders(self):
        source="""
noinline list(int) err panic escape(list(int) values) { return RANGE }
noinline list(int) err panic relay(list(int) values) { return escape(values) }
run(int n) {
    values=[i for i in 1..n]
    saved=relay(values)
    values[1]=20
    print(saved,values)
}
run(5)
"""
        for expression,native in (("values[1:]",True),("copy(values[1:])",False),("values[1:]",True)):
            with self.subTest(expression=expression):
                # Only the leaf body changes. Both signatures, forwarding
                # call and consuming caller remain byte-for-byte identical.
                self.source(source.replace("RANGE",expression))
                self.command("build","-j4")
                self.command("build","-j1","--no-cache","-o","fresh")
                self.assertEqual(self.image.read_bytes(),(self.work/"fresh").read_bytes())
                self.assertEqual(subprocess.check_output([self.image],timeout=5),
                                 b"[2, 3, 4, 5] [1, 20, 3, 4, 5]\n")
                report=self.command("lower").stdout
                for name in (b"escape",b"relay"):
                    signature=b"noinline "+name+b", typed argument frame ABI, packed list arguments, packed list result"
                    self.assertEqual(signature in report,native)

    def test_all_return_paths_must_supply_the_same_layout(self):
        self.output("""
choose(bool reverse) {
    xs = [1, 2, 3, 4]
    if reverse { return xs[:] }
    return xs
}
check(bool flag) {
    ys = choose(flag)
    for y in ys { print(y, end="") }
    ys.append(9)
    print(ys[1], ys[4])
}
check(true)
check(false)
""", '12342 9\n12342 9\n')

    def reuse(self, syntax, checked, encoded, expected, *args):
        log = self.command("build", "--timings", *args).stderr
        self.assertIn(f"reused syntax {syntax}   checked {checked}   encoded {encoded}".encode(), log)
        cold = self.work / "uncached"
        self.command("build", "--no-cache", "-o", cold, *args)
        self.assertEqual(self.image.read_bytes(), cold.read_bytes())
        self.assertEqual(subprocess.check_output([self.image], timeout=5), expected)

    def test_rebuild_after_body_and_spacing_changes(self):
        self.reuse(0, 0, 0, b"11\n")
        self.source(SOURCE.replace("x + 1", "x + 8"))
        self.reuse(2, 2, 2, b"18\n")
        self.source(SOURCE.replace("x + 1", "x + 8").replace("return ", "return   "))
        self.reuse(3, 3, 3, b"18\n")
        self.assertIn(b"cache hit", self.command("build", "--timings").stderr)

    def test_signature_and_return_type_invalidation(self):
        self.command("build")
        self.source(SOURCE.replace("x + 1", '"changed"'))
        self.reuse(2, 0, 0, b"changed\n")
        self.source(SOURCE.replace("a(int x)", "a(str x)").replace("x + 1", "x"))
        self.assertIn(b"cannot convert int to str", self.command("build", status=1).stderr)
        self.assertEqual(subprocess.check_output([self.image], timeout=5), b"changed\n")

    def test_restores_call_relocations_in_machine_order(self):
        program = """first() { return 11 }
second() { return 22 }
third() { return 33 }
pick(int n) {
    if unlikely n == 2 { return first() }
    if likely n == 1 { return second() }
    return third()
}
main() { print(pick(1), pick(2), pick(3)) }
"""
        for start in ["", "xs = [1]; print(xs[0]); "]:
            with self.subTest(start=start):
                text = program.replace("print(pick", start + "print(pick")
                self.source(text)
                self.command("build")
                self.source(text.replace("return 11", "return 13"))
                expected = (b"1\n" if start else b"") + b"22 13 33\n"
                self.reuse(4, 4, 4, expected)

    def test_preserves_positions_and_handlers(self):
        self.source(SOURCE.replace("x + 1", "floordiv(10, x - 10)"))
        self.command("build")
        self.source("\n\n" + self.path.read_text())
        result = self.command("run", "--timings", status=1)
        self.assertIn(b"reused syntax 3   checked 3   encoded 0", result.stderr)
        self.assertIn(b"panic at line 3: DivisionByZero", result.stderr)

    def test_multi_call_relocations_and_cpu_requirements(self):
        program = """value(int x) { return popcount(x) }
twice(int x) { return x * 2 }
main() { print(twice(7), value(7), twice(3), twice(5)) }
"""
        self.source(program)
        self.command("build")
        self.source(program.replace("x * 2", "x * 3"))
        self.reuse(2, 2, 2, b"21 3 9 15\n")
        self.assertIn(b"UnsupportedCpu", self.image.read_bytes())
        self.reuse(0, 0, 0, b"21 3 9 15\n", "--target=v1")
        self.assertNotIn(b"UnsupportedCpu", self.image.read_bytes())

    def test_counted_loops_lists_and_binary_data(self):
        program = r"""sum(int n) {
    list(int) xs = []
    for i in 1..n { xs.append(i) }
    ys = copy(xs)
    ys.reverse()
    print("x\x00y", ys[0])
    return xs.sum()
}
main() { print(sum(40)) }
"""
        self.source(program)
        self.command("build")
        self.source(program.replace("40", "41"))
        self.reuse(1, 1, 1, b"x\x00y 41\n861\n")

    def test_hit_after_warning_replays_diagnostic(self):
        self.source("main() { x = 1 }")
        first = self.command("build")
        self.assertIn(b"warning:", first.stderr)
        self.assertEqual(first.stderr, self.command("build").stderr)
        self.assertIn(b"warnings treated as errors", self.command("build", "-Werror", status=1).stderr)
        self.source("\nmain() { x = 1 }")
        self.assertIn(b"main.q:2:", self.command("build", "-Werror", status=1).stderr)

    def test_imports_by_content_and_resolution(self):
        self.source('#from "link.q" import answer\nmain() { print(answer(3)) }')
        a = self.work / "a.q"
        b = self.work / "b.q"
        link = self.work / "link.q"
        link.symlink_to(a)
        a.write_text("answer(int x) { return x + 1 }")
        b.write_text("answer(int x) { return x + 7 }")
        self.assertEqual(self.command("run").stdout, b"4\n")
        times = a.stat()
        a.write_text("answer(int x) { return x + 5 }")
        os.utime(a, ns=(times.st_atime_ns, times.st_mtime_ns))
        self.assertEqual(self.command("run").stdout, b"8\n")
        link.unlink()
        link.symlink_to(b)
        self.assertEqual(self.command("run").stdout, b"10\n")
        self.command("build", "-o", b, status=1)
        self.assertIn("return x + 7", b.read_text())
        b.unlink()
        self.command("build", status=1)

    def test_cache_envelope_and_corruption(self):
        self.command("build")
        self.assertGreaterEqual(len(self.files()), 3)
        self.assertEqual(len(self.key.read_bytes()), 32)
        self.assertEqual(self.key.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.cache.stat().st_mode & 0o777, 0o700)
        for entry in self.files():
            self.assertRegex(entry.name, r"^qs-[0-9a-f]{64}\.bin$")
            data = entry.read_bytes()
            message = bytes.fromhex(entry.stem[3:]) + data[32:]
            signature = hmac.digest(self.key.read_bytes(), message, hashlib.sha256)
            self.assertEqual(data[:32], signature)
        original = self.image.read_bytes()
        for change in [lambda d: d[:15], lambda d: d[:-1] + bytes([d[-1] ^ 1]), lambda d: d + b"extra"]:
            for entry in self.files():
                entry.write_bytes(change(entry.read_bytes()))
            self.assertIn(b"cache miss", self.command("build", "--timings").stderr)
            self.assertEqual(original, self.image.read_bytes())
            self.assertIn(b"cache hit", self.command("build", "--timings").stderr)

    def test_refuses_untrusted_state_file_and_directory(self):
        self.key.parent.mkdir(parents=True, mode=0o700)
        self.key.write_bytes(b"a" * 32)
        self.key.chmod(0o644)
        self.assertIn(b"cache off", self.command("build", "--timings").stderr)
        self.assertEqual(self.key.read_bytes(), b"a" * 32)
        self.assertFalse(self.files())
        self.key.unlink()
        self.key.symlink_to(self.path)
        self.assertIn(b"cache off", self.command("build", "--timings").stderr)
        self.assertEqual(self.path.read_text(), SOURCE)
        self.key.unlink()
        self.cache.chmod(0o755)
        self.assertIn(b"cache off", self.command("build", "--timings").stderr)
        self.assertFalse(self.files())

    def test_concurrent_publication_and_clean(self):
        def build(index):
            self.command("build", "-o", f"out-{index}")
            return (self.work / f"out-{index}").read_bytes()

        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            copies = list(pool.map(build, range(16)))
        self.assertTrue(all(data == copies[0] for data in copies))
        self.assertIn(b"cache hit", self.command("build", "--timings").stderr)
        self.assertEqual(len(self.files()), len(list(self.cache.iterdir())))
        preserved = self.cache / "other.bin"
        preserved.write_bytes(b"keep")
        symlink = self.cache / ("qs-" + "0" * 64 + ".bin")
        symlink.symlink_to(self.path)
        self.command("cache", "clean")
        self.assertEqual(preserved.read_bytes(), b"keep")
        self.assertTrue(symlink.is_symlink())
        self.assertEqual(self.path.read_text(), SOURCE)
        self.assertEqual(self.files(), [symlink])
        self.assertTrue(self.key.exists())

    def test_disabled_and_profile_changes(self):
        self.assertIn(b"cache off", self.command("build", "--no-cache", "--timings").stderr)
        self.assertFalse(self.cache.exists())
        self.assertFalse(self.key.exists())
        for flags in [(), ("--target=v1",), ("--target=v2",), ("--proof-budget", "2")]:
            self.assertIn(b"cache miss", self.command("build", "--timings", *flags).stderr)
            self.assertIn(b"cache hit", self.command("build", "--timings", *flags).stderr)
        self.assertIn(b"cache hit", self.command("run", "--timings", "-j3").stderr)
        self.assertIn(b"cache miss", self.command("check", "--timings").stderr)

    def test_parallel_incremental_is_identical_to_clean(self):
        lines = [f"step{i}(int x) {{ return x + {i} }}" for i in range(96)]
        lines += ["main() {", "x = 0"] + [f"x = step{i}(x)" for i in range(96)] + ["print(x)", "}"]
        self.source("\n".join(lines))
        self.command("build", "-j4")
        for index in [17, 62, 95]:
            lines[index] = lines[index].replace(f"+ {index}", f"+ {index + 1}")
            self.source("\n".join(lines))
            expected = 4560 + [17, 62, 95].index(index) + 1
            self.reuse(96, 96, 96, f"{expected}\n".encode(), "-j4")

    def test_implicit_entry_reuses_checks(self):
        self.source("twice(int x) { return x * 2 }\nprint(twice(5))\n")
        self.command("build")
        self.source("twice(int x) { return x * 3 }\nprint(twice(5))\n")
        self.reuse(0, 1, 1, b"15\n")
        self.source("twice(int x) { return x * 3 }\nprint(twice(4))\n")
        self.reuse(1, 1, 1, b"12\n")

    def test_deferred_body_decodes_for_bounds_and_signature_change(self):
        text = "items(int x) { return [x,x,x] }\nshow(int x) { print(items(x)) }\nshow(1)"
        self.source(text)
        self.assertIn(b"output: 3 elements", self.command("bounds").stdout)
        self.source(text.replace("show(1)", "show(2)"))
        warm = self.command("bounds", "--timings")
        self.assertIn(b"checked 2", warm.stderr)
        self.assertEqual(warm.stdout, self.command("bounds", "--no-cache").stdout)
        self.source(text.replace("[x,x,x]", '"different"'))
        self.assertEqual(self.command("bounds").stdout, self.command("bounds", "--no-cache").stdout)
        self.assertEqual(self.command("run").stdout, b"different\n")

    def test_reuse_with_interleaved_top_level_declarations(self):
        text = """first(int x) { return x + 5 }
x = first(2)
second(int x) { return x + 2 }
print(second(x))
"""
        self.source(text)
        self.command("build")
        self.source(text.replace("x + 2", "x + 6"))
        self.reuse(1, 1, 1, b"13\n")

    def test_large_build_only_rewrites_changed_groups(self):
        body = [f"step{i}(int x) {{ return x + {i} }}" for i in range(1024)]
        main = ["main() {", "x = 0", *[f"x += step{i}(0)" for i in range(1024)], "print(x)", "}"]

        def rebuild(offset, add):
            self.source("\n".join(body + main).replace("x + 0 }", f"x + {offset} }}").replace("x = 0", f"x = {add}"))
            result = self.command("build", "--timings", "-j4")
            self.command("build", "--no-cache", "-j1", "-o", "direct")
            self.assertEqual(self.image.read_bytes(), (self.work / "direct").read_bytes())
            expected = 523776 + offset + add
            self.assertEqual(subprocess.check_output([self.image], timeout=5), f"{expected}\n".encode())
            return result.stderr

        rebuild(0, 0)
        previous = {file: (file.stat().st_ino, file.read_bytes()) for file in self.files()}
        self.assertIn(b"reused syntax 1024", rebuild(1, 0))
        retained = [f for f, (inode, _) in previous.items() if f.exists() and f.stat().st_ino == inode]
        self.assertGreaterEqual(len(retained), 3)
        changed = [f for f, (_, data) in previous.items()
                   if f.exists() and len(data) > 4096 and f.read_bytes() != data]
        self.assertTrue(changed)
        part = min(changed, key=lambda f: f.stat().st_size)
        part.write_bytes(previous[part][1])
        self.assertNotIn(b"reused syntax 1024", rebuild(1, 1))
        part.unlink()
        self.assertNotIn(b"reused syntax 1024", rebuild(1, 2))
        data = part.read_bytes()
        part.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        self.assertNotIn(b"reused syntax 1024", rebuild(1, 3))
        self.assertIn(b"reused syntax 1024", rebuild(1, 4))
