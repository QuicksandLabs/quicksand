import os
import random
import re
import subprocess

from support import CompilerCase


class LineInput(CompilerCase):
    def records(self, limit, data):
        self.source(f"""
while true {{
    match read_line(stdin, max={limit}) {{
        ok(line) => print(line.len(), line)
        err(TooLong _) => print("long")
        none => break
    }}
}}
""")
        records = data.replace(b"\r\n", b"\n").split(b"\n")
        if not records[-1]:
            records.pop()
        expected = b"".join(
            str(len(line)).encode() + b" " + line + b"\n" if len(line) <= limit else b"long\n"
            for line in records
        )
        result = self.command("run", stdin=data)
        self.assertEqual(result.stdout, expected)

    def test_owned_whole_lines_use_one_header_pointer(self):
        self.source("""
show() {
    print(read_line(stdin), read_line(stdin).len(), int.parse(read_line(stdin)))
}
show()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                stack = self.command("stack", target).stdout
                frame = re.search(rb"show: frame (\d+) bytes", stack)
                self.assertIsNotNone(frame)
                self.assertLessEqual(int(frame[1]), 224)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                for helper in (b"rt_input_whole", b"rt_parse_whole_int", b"rt_leave_owned",
                               b"rt_drop_whole_text", b"rt_print_whole"):
                    self.assertTextHelper(b"<" + helper + b">", listing)
                self.assertNotIn(b"\nrt_input:", listing)
                if level <= 3:
                    self.assertEqual(self.command("run", target, stdin=b"label\nabc\n42\n").stdout,
                                     b"label 3 42\n")
                    self.assertEqual(self.command("run", target, stdin=b"\r\n\n-7").stdout, b" 0 -7\n")
                first = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j4", target)
                self.assertEqual((self.work / "main").read_bytes(), first)

    def test_whole_text_comparisons_and_view_fallback(self):
        self.source("""
show() {
    a = read_line(stdin, max=4096)
    b = read_line(stdin, max=4096)
    print(a == b, a != b, a < b, a <= b, a > b, a >= b, a.startswith(b), a.endswith(b))
}
show()
""")
        pairs = [(b"", b""), (b"a", b"b"), (b"b", b"a"), (b"abc", b"abcd"),
                 (b"abcd", b"abc"), (b"a\x00b", b"a\x00c"), (b"\xff", b"\x80"),
                 (b"x" * 512 + b"a", b"x" * 512 + b"b")]
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertRegex(listing, rb"<rt_compare_whole(?:_target|_auto)?>")
                self.assertRegex(listing, rb"<rt_affix_whole(?:_target|_auto)?>")
                self.assertNotRegex(listing, rb"<rt_(?:compare_text|affix)(?:_target|_auto)?>")
                self.assertTextHelper(b"<rt_input_whole>", listing)
                self.assertRegex(listing, rb"<rt_(?:leave_(?:owned|unique_owned|whole_plain)|release_unique_whole_frame)>")
                if level < 4:
                    for a, b in pairs:
                        expected = " ".join(str(x).lower() for x in (a == b, a != b, a < b, a <= b, a > b, a >= b, a.startswith(b), a.endswith(b)))
                        self.assertEqual(self.command("run", target, stdin=a + b"\n" + b + b"\n").stdout,
                                         expected.encode() + b"\n")
        self.source("""
show() {
    a = read_line(stdin)
    b = read_line(stdin)
    result = a[1:] == b
    print(result, a.len())
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"abc\ncba\n").stdout, b'false 3\n')
        self.assertRegex(self.command("build", "--asm").stdout, rb"<rt_compare_text_span(?:_target|_auto)?>")
        self.source("""
report(tainted bool result) { print(result) }
show() {
    a = read_line(stdin)
    b = read_line(stdin)
    report(a < b)
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"a\nb\n").stdout, b"true\n")
        self.assertRegex(self.command("build", "--asm").stdout, rb"<rt_compare_whole(?:_target|_auto)?>")

    def test_mixed_whole_and_stepped_view_comparisons_after_detachment(self):
        self.source("""
show() {
    source = read_line(stdin)
    view = source[1:]
    wanted = read_line(stdin)
    print(view == wanted)
    snapshot = copy(view)
    source += "!"
    print(snapshot == wanted, source)
    a = read_line(stdin)
    b = read_line(stdin)
    print(a < b)
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"abcdef\nbcdef\na\nb\n").stdout,
                         b'true\ntrue abcdef!\ntrue\n')
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"<rt_view_words>", listing)
        self.assertRegex(listing, rb"<rt_compare_text_span(?:_target|_auto)?>")
        self.assertRegex(listing, rb"<rt_compare_whole(?:_target|_auto)?>")

    def test_whole_text_concatenation_and_growth(self):
        self.source("""
show() {
    a = read_line(stdin)
    b = read_line(stdin)
    combined = a + b
    print(a, b, combined, combined.len())
}
show()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertTextHelper(b"<rt_concat_whole>", listing)
                self.assertTextHelper(b"<rt_leave_owned>", listing)
                self.assertNotRegex(listing, rb"<rt_(?:concat|input|copy|move)>")
                if level <= 3:
                    self.assertEqual(self.command("run", target, stdin=b"alpha\nbeta\n").stdout,
                                     b"alpha beta alphabeta 9\n")
                    self.assertEqual(self.command("run", target, stdin=b"\n\n").stdout, b"   0\n")
        self.source("""
show() {
    text = read_line(stdin)
    saved = copy(text)
    text += "!"
    text += text
    print(saved, text, text.len())
}
show()
""")
        listing = self.command("build", "--asm").stdout
        self.assertTextHelper(b"<rt_extend_whole>", listing)
        self.assertNotIn(b"<rt_text_extend>", listing)
        self.assertEqual(self.command("run", stdin=b"alpha\n").stdout, b"alpha alpha!alpha! 12\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b" !! 2\n")
        self.source("""
show() heap(0) { a = read_line(stdin); b = read_line(stdin); print(a + b) }
match show() { err(OutOfMemory _) => print("rejected") }
""")
        self.assertEqual(self.command("run", stdin=b"\n\n").stdout, b"rejected\n")
        self.assertTextHelper(b"<rt_concat_whole>", self.command("build", "--asm").stdout)
        self.source("""
show() heap(0) { a = read_line(stdin); a += ""; print(a.len()) }
show()
""")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"0\n")
        self.source("""
show() {
    a = read_line(stdin)
    b = read_line(stdin)
    combined = a + b[1:]
    print(combined)
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"abc\ndef\n").stdout, b'abcef\n')
        self.assertTextHelper(b"<rt_concat_text_spans>", self.command("build", "--asm").stdout)

    def test_whole_text_large_self_append(self):
        self.source("""
show() {
    text = read_line(stdin, max=200000)
    text += text
    print(text.len(), text)
}
show()
""")
        line = (b"abcXYZ" * 25000)
        result = self.command("run", stdin=line + b"\n")
        self.assertTrue(result.stdout == b"300000 " + line * 2 + b"\n")
        self.assertIn(b"<rt_unique_extend_self>", self.command("build", "--asm").stdout)

    def test_static_whole_text_choices_and_copy(self):
        self.source("""
choose() heap(0) {
    code = read_int(stdin)
    text = "41"
    if code < 0 { text = "7" } else if code > 0 { text = "123" }
    saved = text
    text = "9"
    print(saved, text, saved.len(), int.parse(saved))
}
choose()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                stack = self.command("stack", target).stdout
                frame = re.search(rb"choose: frame (\d+) bytes", stack)
                self.assertIsNotNone(frame)
                self.assertLessEqual(int(frame[1]), 208)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertIn(b"<rt_parse_whole_int>", listing)
                self.assertIn(b"<rt_leave_empty>", listing)
                self.assertNotRegex(listing, rb"<rt_(?:text|copy|move|drop|leave_owned)>")
                if level <= 3:
                    for data, expected in ((b"-1\n", b"7 9 1 7\n"), (b"0\n", b"41 9 2 41\n"),
                                           (b"1\n", b"123 9 3 123\n")):
                        self.assertEqual(self.command("run", target, stdin=data).stdout, expected)
        self.source("""
choose(int flag) heap(0) {
    text = "abc"
    if flag == 0 { text = "" }
    saved = text
    text = "new"
    print(saved, text, saved.len())
}
choose(0)
choose(1)
""")
        self.assertEqual(self.command("run").stdout, b" new 0\nabc new 3\n")
        self.source("""
choose() {
    text = "abc"
    saved = text
    print(saved[1:], text)
}
choose()
""")
        self.assertEqual(self.command("run").stdout, b'bc abc\n')
        self.assertNotIn(b"<rt_text>", self.command("build", "--asm").stdout)

    def test_static_text_with_owned_header_and_live_registers(self):
        self.source("""
show() {
    name = read_line(stdin)
    label = "present"
    if name.len() == 0 { label = "empty" }
    saved = label
    label = "ok"
    print(saved, label, name, name.len())
}
show()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_input_whole>", listing)
        self.assertTextHelper(b"<rt_leave_owned>", listing)
        self.assertNotRegex(listing, rb"<rt_(?:text|copy|move)>")
        self.assertEqual(self.command("run", stdin=b"sample\n").stdout, b"present ok sample 6\n")
        self.assertEqual(self.command("run", stdin=b"\n").stdout, b"empty ok  0\n")
        self.source("""
show(int code) {
    edi int stable = code + 17
    r8d int second = code + 31
    text = "first"
    if code < 0 { text = "second" }
    saved = text
    text = "changed"
    print(stable, second, saved, text)
}
show(-1)
show(2)
""")
        self.assertEqual(self.command("run").stdout, b"16 30 second changed\n19 33 first changed\n")
        self.assertNotRegex(self.command("build", "--asm").stdout, rb"<rt_(?:text|copy|move)>")

    def test_owned_text_copy_move_and_fallback(self):
        self.source("""
show() {
    first = read_line(stdin)
    saved = first
    print(first, saved)
    first = read_line(stdin)
    print(saved, first, saved.len())
}
show()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                for helper in (b"rt_move_unique_whole_text", b"rt_unique_input_whole",
                               b"rt_leave_unique_owned"):
                    self.assertIn(b"<" + helper + b">", listing)
                self.assertNotIn(b"<rt_copy_whole_text>", listing)
                self.assertNotIn(b"<rt_drop_whole_text>", listing)
                self.assertNotRegex(listing, rb"<rt_(?:input|copy|move)>")
                if level <= 3:
                    self.assertEqual(self.command("run", target, stdin=b"alpha\nbeta\n").stdout,
                                     b"alpha alpha\nalpha beta 5\n")
                    self.assertEqual(self.command("run", target, stdin=b"\nother\n").stdout,
                                     b" \n other 0\n")
        self.source("""
show() {
    first = read_line(stdin)
    saved = first
    saved = "literal"
    print(first, saved)
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"owned\n").stdout, b"owned literal\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_unique_input_whole>",listing)
        self.assertIn(b"<rt_drop_unique_whole_text>",listing)
        self.assertNotRegex(listing,rb"<rt_(?:input|copy|move)>")
        self.assertNotIn(b"<rt_copy_whole_text>",listing)
        self.source("""
show() {
    first = read_line(stdin)
    saved = first
    print(first, saved[1:])
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b'abc bc\n')
        listing=self.command("build","--asm","--no-cache").stdout
        for helper in (b"<rt_unique_input_whole>",b"<rt_view_text_span>",b"<rt_drop_unique_whole_text>"):
            self.assertIn(helper,listing)
        for helper in (b"<rt_copy_whole_text>",b"<rt_drop_whole_text>",b"<rt_view_text_owned_whole>"):
            self.assertNotIn(helper,listing)

    def test_one_owner_spans_across_earlier_print_and_failure(self):
        source="""
noinline raw() {
    first=read_line(stdin)
    saved=first
    print(first,saved[1:][1:],saved[:2])
}
noinline wide() {
    first=utf16(read_line(stdin))
    saved=first
    print(first,saved[1:][2:],saved[:1])
}
raw()
wide()
"""
        self.source(source)
        for profile in ("v1","v3"):
            flags=("--target="+profile,)
            self.assertEqual(self.command("run",*flags,stdin="abcde\na😀b\n".encode()).stdout,
                             "abcde cde ab\na😀b b a\n".encode())
            listing=self.command("build","--asm","--no-cache",*flags).stdout
            for helper in (b"<rt_view_text_span>",b"<rt_view_text_span16>",b"<rt_drop_unique_whole_text>"):
                self.assertIn(helper,listing)
            for helper in (b"<rt_copy_whole_text>",b"<rt_move_whole_text>",b"<rt_drop_whole_text>"):
                self.assertNotIn(helper,listing)
            cold=(self.work/"main").read_bytes()
            self.command("build",*flags)
            self.assertEqual((self.work/"main").read_bytes(),cold)
        self.source("""
noinline check() {
    first=utf16(read_line(stdin))
    saved=first
    print(first,saved[2:])
    return 1
}
match check() {ok(x)=>print(x); err(e)=>print(e)}
match check() {ok(x)=>print(x); err(e)=>print(e)}
""")
        self.assertEqual(self.command("run",stdin="a😀b\nabc\n".encode()).stdout,
                         b"InvalidEncoding\nabc c\n1\n")
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_view_text_span16>",listing)
        self.assertNotIn(b"<rt_copy_whole_text>",listing)

    def test_owned_text_copy_paths_and_failed_replacement(self):
        self.source("""
show() {
    first = read_line(stdin)
    other = read_line(stdin)
    if first.len() == 0 { first = other }
    saved = first
    other = read_line(stdin)
    print(first, saved, other)
}
show()
""")
        self.assertEqual(self.command("run", stdin=b"\nsecond\nthird\n").stdout, b"second second third\n")
        self.assertEqual(self.command("run", stdin=b"first\nsecond\nthird\n").stdout, b"first first third\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_move_unique_whole_text>", listing)
        self.assertNotIn(b"<rt_copy_whole_text>", listing)
        self.assertNotIn(b"<rt_drop_whole_text>", listing)
        self.source("""
show() heap(128) {
    first = read_line(stdin)
    saved = first
    print(first, saved)
    first = read_line(stdin)
    print(saved, first)
}
match show() { err(OutOfMemory _) => print("rejected") }
print(read_line(stdin))
""")
        data = b"one\n" + b"x" * 4095 + b"\r\nnext\n"
        self.assertEqual(self.command("run", stdin=data).stdout, b"one one\nrejected\nnext\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_move_unique_whole_text>", listing)
        self.assertNotIn(b"<rt_copy_whole_text>", listing)
        self.assertNotIn(b"<rt_drop_whole_text>", listing)

    def test_descriptor_free_frame_spills_and_tail_entry(self):
        values = ", ".join("abcdefgh")
        source = "collect() {\n" + "".join(f"    {c} = read_int(stdin)\n" for c in "abcdefgh")
        source += f"    print({values}, a+b+c+d+e+f+g+h)\n}}\ncollect()"
        for profile in ("v1", "v3"):
            with self.subTest(profile=profile):
                self.source(source)
                data = b"1\n2\n3\n4\n5\n6\n7\n8\n"
                self.assertEqual(self.command("run", f"--target={profile}", stdin=data).stdout,
                                 b"1 2 3 4 5 6 7 8 36\n")
        self.source("""
show() { print(read_line(stdin)) }
relay() { become show() }
relay()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertTextHelper(b"<rt_leave_owned>", listing)
        self.assertEqual(self.command("run", stdin=b"tail\n").stdout, b"tail\n")
        self.source("""
take() { return read_int(stdin) }
relay() { become take() }
print(relay())
""")
        self.assertEqual(self.command("run", stdin=b"42\n").stdout, b"42\n")
        self.assertEqual(self.command("run", stdin=b"bad\n", status=1).stderr,
                         b"err at line 2: InvalidInteger\n")

    def test_descriptor_free_exact_stack_threshold_with_live_owner(self):
        source = """
probe() stack(LIMIT) { int64 x = read_int(stdin); print(x + 1) }
outer() {
    held = read_line(stdin)
    match probe() { panic(e) => print(e) err(e) => print(e) }
    print(held)
}
outer()
"""
        self.source(source.replace("LIMIT", "1024"))
        report = self.command("stack").stdout
        frame = re.search(rb"probe: frame (\d+) bytes", report)
        self.assertIsNotNone(frame)
        budget = int(frame[1])
        self.assertLessEqual(budget, 192)
        self.source(source.replace("LIMIT", str(budget)))
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_leave_empty>", listing)
        self.assertTextHelper(b"<rt_leave_whole_plain>", listing)
        self.assertEqual(self.command("run", stdin=b"retained\n42\n").stdout, b"43\nretained\n")
        self.assertEqual(self.command("run", stdin=b"retained\nbad\n").stdout,
                         b"InvalidInteger\nretained\n")
        self.source(source.replace("LIMIT", str(budget - 1)))
        self.assertEqual(self.command("run", stdin=b"retained\n42\n").stdout,
                         b"StackOverflow\nretained\n")

    def test_code_only_failures_and_discarded_payloads(self):
        self.source("""
show() stack(1024) {
    match read_int(stdin) {
        ok(n) => print(n + 1)
        err(InvalidInteger _) => print("invalid")
        none => print("empty")
    }
}
show()
""")
        for level in (1, 2, 3, 4):
            with self.subTest(level=level):
                target = f"--target=v{level}"
                report = self.command("stack", target).stdout
                frame = re.search(rb"show: frame (\d+) bytes", report)
                self.assertIsNotNone(frame)
                self.assertLessEqual(int(frame[1]), 192)
                listing = self.command("build", "--asm", "--no-cache", target).stdout
                self.assertRegex(listing, rb"<rt_fail_code(?:_only)?>")
                self.assertIn(b"<rt_catch_discard>", listing)
                self.assertIn(b"<rt_leave_empty>", listing)
                self.assertNotRegex(listing, rb"<rt_(?:fail|catch)>")
                if level < 4:
                    self.assertEqual(self.command("run", target, stdin=b"42\n").stdout, b"43\n")
                    self.assertEqual(self.command("run", target, stdin=b"bad\n").stdout, b"invalid\n")
                    self.assertEqual(self.command("run", target, stdin=b"").stdout, b"empty\n")
                    failure = self.command("run", target, stdin=b"2147483647\n", status=1)
                    self.assertEqual(failure.stderr, b"panic at line 4: IntegerOverflow\n")
        self.source("""
fail() { panic("custom") }
match fail() { panic(_) => print("handled") }
match fail() { panic(e) => print(e) }
""")
        self.assertEqual(self.command("run").stdout, b"handled\ncustom\n")
        listing = self.command("build", "--asm").stdout
        for helper in (b"rt_catch_discard", b"rt_catch_static_header_span", b"rt_fail_static_header"):
            self.assertTextHelper(b"<" + helper + b">", listing)
        self.assertNotIn(b"<rt_catch>",listing)
        self.assertNotIn(b"<rt_fail>", listing)
        self.source("""
noinline fail(int n) { panic("dynamic " + str(n)) }
match fail(read_int(stdin)) { panic(e) => print(e) }
""")
        self.assertEqual(self.command("run", stdin=b"42\n").stdout, b"dynamic 42\n")
        listing=self.command("build","--asm").stdout
        self.assertIn(b"<rt_fail_move_header>",listing)
        self.assertIn(b"<rt_catch>",listing)
        self.assertNotIn(b"<rt_catch_static_header_span>",listing)
        self.assertNotIn(b"<rt_fail>",self.command("build","--asm").stdout)

    def test_descriptor_free_scalar_limit_and_failure(self):
        self.source("""
show() stack(1024) { int64 x = read_int(stdin); print(x + 1) }
show()
""")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_leave_empty>", listing)
        self.assertEqual(self.command("run", stdin=b"42\n").stdout, b"43\n")
        failed = self.command("run", stdin=b"bad\n", status=1)
        self.assertEqual(failed.stderr, b"err at line 2: InvalidInteger\n")

    def test_whole_line_cleanup_limits_and_view_fallback(self):
        self.source("""
show() {
    print(read_line(stdin), int.parse(read_line(stdin)))
}
show()
""")
        bad = self.command("run", stdin=b"label\ninvalid\n", status=1)
        self.assertEqual((bad.stdout, bad.stderr), (b"", b"err at line 3: InvalidInteger\n"))
        self.source("""
show() heap(0) { print(int.parse(read_line(stdin))) }
show()
""")
        failed = self.command("run", stdin=b"42\n", status=1)
        self.assertIn(b"OutOfMemory", failed.stderr)
        self.assertNotIn(b"storage imbalance", failed.stderr)
        self.source("""
show() heap(16) { print(read_line(stdin)) }
match show() { err(OutOfMemory _) => print("rejected") }
print(read_line(stdin))
""")
        data = b"x" * 4095 + b"\r\nnext\n"
        self.assertEqual(self.command("run", stdin=data).stdout, b"rejected\nnext\n")
        self.source('for i in 0..3 { print(read_line(stdin)) }')
        self.assertEqual(self.command("run", stdin=b"one\n\nthree\nfour").stdout, b"one\n\nthree\nfour\n")
        self.source('print(read_line(stdin)[1:])')
        listing = self.command("build", "--asm").stdout
        self.assertTextHelper(b"<rt_input_whole>", listing)
        self.assertEqual(self.command("run", stdin=b"abc\n").stdout, b"bc\n")

    def test_whole_line_output_failure_releases_owned_storage(self):
        self.source('print(read_line(stdin))')
        self.command("build")
        with open("/dev/full", "wb") as sink:
            result = subprocess.run([self.work / "main"], input=b"owned\n", stdout=sink,
                                    stderr=subprocess.PIPE, timeout=10)
        self.assertEqual((result.returncode, result.stderr), (1, b"err at line 1: WriteFailed\n"))

    def test_crlf_and_cap_at_buffer_boundaries(self):
        for limit in [0, 1, 15, 16, 17, 4094, 4095, 4096, 8192]:
            with self.subTest(limit=limit):
                self.records(limit, b"a" * 4095 + b"\r\nb\n" + b"x" * limit + b"\r\n" +
                             b"c" * limit + b"\r\r\n\n" + b"d" * (limit + 1) + b"\nend\r")

    def test_arbitrary_binary_lines_and_oversized_recovery(self):
        rng = random.Random(79429)
        binary = bytearray()
        for length in [1, 4095, 4096, 4097, 65535, 1, 3, 0, 17, 33, 128, 160000]:
            line = rng.randbytes(length).replace(b"\n", b"\x00")
            binary.extend(line)
            binary.extend(rng.choice([b"\r\n", b"\r\r\n", b"\n"]))
        binary.extend(b"ok\nlast")
        for limit in [32, 4096, 65535, 200000]:
            with self.subTest(limit=limit):
                self.records(limit, bytes(binary))

    def test_short_reads_without_a_terminator_do_not_delay_cap_failure(self):
        self.source('match read_line(stdin, max=2) { err(TooLong _) => print("rejected") }')
        self.command("build")
        with subprocess.Popen([self.work / "main"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as child:
            try:
                child.stdin.write(b"abc")
                child.stdin.flush()
                self.assertEqual(child.wait(timeout=4), 0)
                self.assertEqual(child.stdout.read(), b"rejected\n")
                self.assertEqual(child.stderr.read(), b"")
            finally:
                if child.poll() is None:
                    child.kill()

    def test_quota_failure_discards_only_the_failed_record(self):
        self.source("""
small() heap(16) { return read_line(stdin) }
match small() { err(OutOfMemory _) => print("rejected") }
print(read_line(stdin))
""")
        for length in [8, 17, 4094, 4095, 4096, 4097, 65535]:
            with self.subTest(length=length):
                result = self.command("run", stdin=b"x" * length + b"\r\nnext\n")
                self.assertEqual(result.stdout, b"rejected\nnext\n")
        self.source('read() heap(0) { return read_line(stdin, max=0) }\nprint(read())')
        self.assertEqual(self.command("run", stdin=b"\r\n").stdout, b"\n")

    def test_real_input_errors_and_plain_sse2_requirements(self):
        self.source('match read_line(stdin) { err(ReadFailed _) => print("failed") }')
        self.command("build")
        binary = self.work / "main"
        self.assertNotIn(b"UnsupportedCpu", binary.read_bytes())
        fd = os.open(self.work, os.O_RDONLY | os.O_DIRECTORY)
        try:
            result = subprocess.run([binary], stdin=fd, capture_output=True, timeout=5)
        finally:
            os.close(fd)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"failed\n", b""))

    def test_override_result_obeys_byte_cap_and_taint(self):
        (self.work / "source.q").write_text('read_line(int max = 5) { return "éé" }')
        self.output("""
#import "source.q" as memory
read() {
    let max = 2 + 1
    apply (io = memory) { return read_line(stdin, max=max) }
}
exact() { apply (io = memory) { return read_line(stdin, max=4) } }
match read() { err(TooLong _) => print("long") }
print(exact())
""", "long\néé\n")
        self.reject("""
#import "source.q" as memory
apply (io = memory) { str trusted = read_line(stdin, max = 4) }
""", "tainted")
