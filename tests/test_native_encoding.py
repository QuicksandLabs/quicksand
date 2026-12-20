import os
import shutil
import subprocess

from test_native_zmm import WideVectorChecks, X, Y


def kernels():
    lines = []
    for item, sizes in [("int", (2, 3, 4)), ("float", (2, 3, 4, 8, 16)), ("double", (2, 3, 4, 8))]:
        for size in sizes:
            kind = item + str(size)
            first = ", ".join(str(i + 1) for i in range(size))
            second = ", ".join(str(6 - i) for i in range(size))
            lines.extend([f"kernel_{kind}({kind} a, {kind} b) {{ encoding(BASE) {{",
                          "x = a * b + 3", "y = b - a * 2", "print(x.sum(), y.sum(), x.dot(y), -x)"])
            if item == "int":
                lines.append("print(~x, x&y, x|y, x^y)")
            else:
                lines.append("print(fma(x,y,x), sqrt(y*y), x/2)")
            for i, op in enumerate(("==", "!=", "<", "<=", ">", ">=")):
                m = f"m{i}"
                lines.extend([f"{m} = x {op} y",
                              f"print({m}.sum(),{m}.any(),{m}.all(), ({m}==!{m}).sum(), select({m}, x, y).sum())"])
            lines.extend(["for j in 1..6 { x = select(x < y, x - 3, x + 2); y = y - 2 }",
                          "print(x, y)", "}}",
                          f"encoding(BASE) {{ kernel_{kind}({kind}({first}), {kind}({second})) }}"])
    return "\n".join(lines)


class Encoding(WideVectorChecks):
    def check_qemu(self, cpu, expected=None):
        emulator = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if not emulator:
            return
        result = subprocess.run([emulator, "-cpu", cpu, self.work / "main"], capture_output=True, timeout=5)
        if expected is None:
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(b"UnsupportedCpu", result.stderr)
            self.assertEqual(result.stdout, b"")
        else:
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, expected)

    def requirements(self, *args):
        return self.command("hints", "cpu", *args).stdout.split(b"Required extensions")[-1]

    def test_all_lanes_spills_masks_and_aliases(self):
        source = kernels()
        self.source(source.replace("encoding(BASE)", "if true"))
        baseline = self.command("run", "--target=v1").stdout
        for form in ("vex", "short", "ymm", "evex"):
            with self.subTest(form=form):
                self.source(source.replace("BASE", form))
                target = "--target=v3" if form == "short" else "--target=v4"
                code = self.command("build", target, "--asm").stdout
                if form != "evex":
                    self.assertNotIn(b"zmm", code)
                    self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), baseline)
                    continue
                for instruction in (b"vpcmpd k1", b"vpaddd xmm", b"vpmulld xmm", b"vpternlogd ymm",
                                    b"vshufpd xmm", b"vpmovsxdq ymm", b"vcmppd k1", b"vptestmd k1"):
                    self.assertIn(instruction, code)
                guards = self.requirements(target)
                self.assertIn(b"AVX-512F", guards)
                self.assertIn(b"AVX-512VL", guards)
                self.assertNotIn(b"AVX-512BW", guards)
                self.assertNotIn(b" FMA", guards)
                self.run_v4(baseline.decode())
                self.compare_evex(code)

    def test_scalar_evex_does_not_require_vector_length_or_fma(self):
        source = """
kernel(float a, double b, uint64 n) { encoding(BASE) {
    print(a+1, a*2, 1-a, a/3.0, sqrt(a), fma(a,a,a), a<=0)
    print(b+1, b*2, 1-b, b/3.0, sqrt(b), fma(b,b,b), b<=0)
    print((double)n, (float)n, (int64)a, (uint64)b)
    print(((double)a) < b, ((double)a) == b, ((double)a) > b, ((double)a) != b)
}}
kernel(2.5,3.5,18446744073709551615)
kernel(-4.5,2.5,42)
"""
        self.source(source.replace("encoding(BASE)", "if true"))
        expected = self.command("run", "--target=v1").stdout.decode()
        self.source(source.replace("BASE", "evex"))
        code = self.command("build", "--asm", "--target=v4").stdout
        for instruction in (b"vfmadd213ss", b"vfmadd213sd", b"vcmpsd k1", b"vcvttsd2si", b"vucomisd", b"vdivss"):
            self.assertIn(instruction, code)
        self.assertNotIn(b"vzeroupper", code)
        required = self.requirements("--target=v4")
        self.assertIn(b"AVX-512F", required)
        self.assertNotIn(b"AVX-512VL", required)
        self.assertNotIn(b" FMA", required)
        self.run_v4(expected)
        self.compare_evex(code)

    def test_vex_128_needs_avx_but_not_avx2(self):
        self.source("""
work(float4 x) { encoding(vex) { return (x * 3 + 1).sum() } }
print(work(float4(1,2,3,4)))
""")
        code = self.command("build", "--asm").stdout
        self.assertIn(b"vmulps xmm", code)
        self.assertIn(b"vaddps xmm", code)
        self.assertNotIn(b"vzeroupper", code)
        self.assertTrue(self.requirements().strip().endswith(b" AVX"))
        self.check_qemu("max,-avx2", b"34.0\n")
        self.check_qemu("max,-avx")
        self.check_qemu("max,-xsave")

    def test_width_cap_for_lexical_regions_and_pinned_stack(self):
        self.source(f"""
inline work(float16 a, double8 b) {{
    rbx int64 stamp = 10
    encoding(ymm) {{
        x = a + 1
        y = b - 2
        print(stamp, x.sum(), y.sum())
        encoding(vex) {{ x = x - 1; y = select(y < 0, y, y + 2) }}
        print(x.sum(), y.sum())
    }}
    release stamp
    return stamp
}}
encoding(ymm) {{ print(work({X}, {Y})) }}
""")
        code = self.command("build", "--asm", "--target=v4").stdout
        self.assertIn(b"vaddps ymm", code)
        self.assertNotIn(b"zmm", code)
        self.assertNotIn(b"AVX-512", self.requirements("--target=v4"))
        self.assertIn(b"encoding(ymm, vex)", self.command("lower", "--target=v4").stdout)
        expected = b"10 152.0 20.0\n136.0 34.0\n10\n"
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), expected)
        self.assertIn(b"zmm", self.build_uncapped())

    def build_uncapped(self):
        self.source(self.path.read_text().replace("encoding(ymm)", "if true"))
        return self.command("build", "--asm", "--target=v4").stdout

    def test_live_across_width_transitions(self):
        source = f"""
work(float16 x, double8 y, int count) {{
    a = x
    b = y
    for i in 0..count {{
        encoding(ymm) {{ a = a + 1; b = b - 1 }}
        if i % 3 == 0 {{ a = a - 2; b = b + 1 }}
        encoding(vex) {{ a = select(a < 5, a, a - 3); b = select(b < 0, -b, b) }}
        a = a * 2
        b = b + 3
    }}
    print(a, b)
}}
work({X}, {Y}, 8)
"""
        self.source(source.replace("encoding(vex)", "if true"))
        expected = self.command("run", "--target=v1").stdout.decode()
        self.source(source)
        self.assertEqual(self.command("run").stdout.decode(), expected)
        code = self.command("build", "--target=v4", "--asm").stdout
        self.assertIn(b"vaddps ymm", code)
        self.assertIn(b"vmulps zmm", code)
        self.run_v4(expected)

    def test_evex_with_ymm_cap_composes_in_either_order(self):
        source = f"""
work(float16 x, double8 y) {{
    encoding(ymm) {{
        encoding(evex) {{
            rbx int64 stamp = 7
            a = x * 2 - 3
            b = y * 4 - 1
            mask = x <= 12
            print(mask.sum(), (!mask).sum(), mask.any(), mask.all(), (mask ^ !mask).all())
            print(stamp, a.dot(x), b.dot(y), fma(a, x, x).sum(), fma(b, y, y).sum())
            print(select(mask, a, -a), select(b > 13, b, -b))
            for i in 0..4 {{
                a = select(a < 8, a + 1, a - 2)
                b = select(b > 16, 2 - b, b + 3)
            }}
            print(a, b, sqrt(a * a).sum(), sqrt(b * b).sum())
        }}
    }}
}}
encoding(evex) {{ encoding(ymm) {{ work({X}, {Y}) }} }}
"""
        self.source(source.replace("encoding(evex)", "if true"))
        expected = self.command("run", "--target=v1").stdout.decode()
        self.source(source)
        code = self.command("build", "--asm", "--target=v4").stdout
        self.assertNotIn(b"zmm", code)
        for name in (b"vptestmd k1, ymm", b"vpmovsxdq ymm", b"vfmadd213ps ymm", b"vfmadd213pd ymm",
                     b"kmovw edx, k1", b"vpternlogd ymm", b"vsqrtpd ymm", b"vsqrtps ymm"):
            self.assertIn(name, code)
        self.assertIn(b"AVX-512VL", self.requirements("--target=v4"))
        self.assertIn(b"2 x vmulps ymm  encoding(ymm, evex)", self.command("lower", "--target=v4").stdout)
        self.run_v4(expected)
        self.compare_evex(code)

    def test_table_cap_and_report(self):
        self.source("""
encoding(ymm) {
    d = {i:i for i in 1..150}
    print(d[98])
}
""")
        self.assertIn(b"load limit 7/8   32 byte AVX2 groups", self.command("layout", "--target=v4").stdout)
        self.assertNotIn(b"AVX-512", self.requirements("--target=v4"))
        self.assertEqual(self.command("run", "--target=v4").stdout, b"98\n")

    def test_inactive_encoding_does_not_change_requirements(self):
        self.source(f"""
work(int n) {{
    if n < 0 {{
        encoding(evex) {{ print(({X} * 2).sum()) }}
    }}
    return n + 1
}}
print(work(2))
""")
        code = self.command("build", "--asm", "--target=v4").stdout
        self.assertIn(b"vmulps zmm", code)
        self.assertNotIn(b"xgetbv", code)
        self.assertIn(b"none", self.requirements("--target=v4"))
        self.check_qemu("qemu64", b"3\n")

    def test_zeroupper_reports_hot_cold_and_failure_edges(self):
        self.source("""work(int x, float8 a) {
    encoding(vex) {
        b = a * 2
        y = x + 1
        if unlikely x < 0 { return (b * 3).sum() }
        return (b + (float)y).sum()
    }
}
print(work(int.parse(read_line(stdin)),float8(1,2,3,4,5,6,7,8)))
""")
        code = self.command("build", "--asm").stdout
        report = self.command("lower").stdout
        self.assertEqual(report.count(b"vzeroupper"), code.count(b"vzeroupper"))
        self.assertIn(b"line 4  vzeroupper on slow path", report)
        self.assertIn(b"line 5  vzeroupper before boundary", report)
        self.assertIn(b"line 6  vzeroupper before boundary", report)
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"88.0\n")
        self.assertEqual(self.command("run", stdin=b"-1\n").stdout, b"216.0\n")
        failure = self.command("run", stdin=b"2147483647\n", status=1)
        self.assertIn(b"IntegerOverflow", failure.stderr)
        self.assertIn(b"line 4", failure.stderr)

    def test_short_forms_for_accumulator_and_sign_extension(self):
        self.source("""work(int x, int64 y) {
    encoding(short) {
        print(x+34567, x-34567, x|34567, x&34567, x^34567)
        print(y+34567,y-34567,y|34567,y&34567,y^34567)
    }
}
work(1,2)
""")
        expected = b"34568 -34566 34567 1 34566\n34569 -34565 34567 2 34565\n"
        self.assertEqual(self.command("run", "--target=v1").stdout, expected)
        asm = self.command("build", "--asm").stdout
        for code in (b"05", b"2d", b"0d", b"25", b"35"):
            self.assertIn(b" " + code + b"07870000 ", asm)
            self.assertIn(b" 48" + code + b"07870000 ", asm)
        self.assertIn(b"cdqe", asm)
        self.assertNotIn(b"cpuid", asm)

    def test_dispatch_guarded_by_exact_vector_extension(self):
        self.source("""work(float4 a) {
    dispatch(avx512vl,default) {
        comptime if target.vector.bytes > 16 {
            encoding(evex) { return (a * 3).sum() }
        } else { return a.sum() }
    }
}
print(work(float4(1,2,3,4)))
""")
        asm = self.command("build", "--asm").stdout
        self.assertIn(b"vmulps xmm", asm)
        self.assertIn(b"none", self.requirements())
        self.check_qemu("qemu64", b"10.0\n")
        self.check_qemu("max,-avx512f", b"10.0\n")
        self.run_v4("30.0\n")
        self.source(self.path.read_text().replace("avx512vl", "avx512f"))
        self.assertIn(b"requires AVX-512VL", self.command("build", status=1).stderr)

    def test_cached_forms_relocate_and_scope(self):
        source = f"""
one(float4 a) {{ encoding(evex) {{ return fma(a,a,a).sum() }} }}
two(float16 a) {{ encoding(ymm) {{ encoding(evex) {{ return (a * 3).sum() }} }} }}
three(double8 a) {{ encoding(vex) {{ return (a - 1).sum() }} }}
main() {{ print(one(float4(1,2,3,4)), two({X}), three({Y}), 41) }}
"""
        self.source(source)
        self.command("build", "--target=v4", "-j1")
        self.source(source.replace("41", "42"))
        hot = self.command("build", "--target=v4", "-j4", "--timings", "--asm")
        self.assertIn(b"reused syntax 3   checked 3   encoded 3", hot.stderr)
        fresh = self.command("build", "--target=v4", "--no-cache", "--asm", "-o", "fresh")
        self.assertEqual(hot.stdout, fresh.stdout)
        self.assertEqual((self.work / "main").read_bytes(), (self.work / "fresh").read_bytes())
        self.run_v4("40.0 408.0 28.0 42\n")
        self.source("\n\n" + source)
        relocated = self.command("build", "--target=v4", "--timings")
        self.assertIn(b"reused syntax 3   checked 3", relocated.stderr)
        report = self.command("lower", "--target=v4").stdout
        self.assertIn(b"line 4  vfmadd213ps xmm  encoding(evex)", report)
        self.assertIn(b"line 5  2 x vmulps ymm  encoding(ymm, evex)", report)
        self.assertIn(b"line 6  2 x vsubpd  encoding(vex)", report)

    def test_rejected_targets_and_scopes(self):
        cases = [
            ("encoding(tiny) {}", "v3", "unknown encoding"),
            ("encoding(no_vzeroupper) {}", "v4", "requires an unsafe block"),
            ("encoding(evex) { print(1) }", "v3", "unavailable"),
            ("encoding(vex) { print(1) }", "v2", "unavailable"),
            ("encoding(vex) {apply(cpu=cpu.limit(v2)) { print(1) }}", "v4", "unavailable on target v2"),
            ("encoding(ymm) {encoding(evex) { print(1) }}", "v3", "unavailable"),
        ]
        for code, target, reason in cases:
            with self.subTest(code=code):
                self.source(code)
                result = self.command("build", "--target=" + target, status=1)
                self.assertIn(reason, result.stderr.decode())
        for level in range(1, 5):
            forms = self.command("lower", "--forms", f"--target=v{level}").stdout
            self.assertIn(b"encoding(short)", forms)
            self.assertIn(b"encoding(ymm)", forms)
            self.assertEqual(b"encoding(vex)" in forms, level >= 3)
            self.assertEqual(b"encoding(evex)" in forms, level == 4)
