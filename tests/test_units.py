import json
import random
from fractions import Fraction

from support import CompilerCase


class Units(CompilerCase):
    def test_spec_operators_and_cancellation(self):
        self.output("""unit m
unit km = 1000 m
unit N = kg * m / s^2
wait_in_ms(int(ms) wait) { return wait }
timeout = 5s
size = 512MiB
print(wait_in_ms(timeout + 250ms))
print(size / timeout, size / 4KiB, floordiv(size,timeout), floordiv(size,4KiB))
print(3kg*4m/(2s*3s), 1N == 1kg*1m/(1s*1s))
print(2km+350m, 1km == 1000m, 9m % 4m)
""", "5250ms\n102.4MiB/s 131072.0 102MiB/s 131072\n2.0N true\n2350m true 1m\n")

    def test_time_size_data_and_all_si_bases(self):
        self.output("""print(1B==8b, 1KB==1000B, 1KiB==1024B, 1MiB==1024KiB, 1GiB==1024MiB)
print(1GB==1000MB, 1Gb==1000Mb, 1Gb==125MB, 1KB+1KiB, 0b, 0b1010)
print(1d==24h, 1h==60min, 1min==60s, 1s==1000ms, 1ms==1000us, 1us==1000ns)
print(1d > 1ns, 26h + 10min + 5008us)
print(3m, 4kg, 5s, 6A, 7K, 8mol, 9cd)
print(1kg==1000g, 10mm==1cm, 1m == 1000000um)
""", """true true true true true
true true true 2024B 0b 10
true true true true true true
true 94200005008us
3m 4kg 5s 6A 7K 8mol 9cd
true true true
""")

    def test_named_scale_and_derived_types(self):
        self.output("""unit tick
unit bar = 12 tick
unit packet = 4*bar
unit channel
unit rate = tick / channel
rate_per(int(channel) count, int(tick) amount) { return floordiv(amount,count) }
int(tick) panic(IntegerOverflow) size(int(bar) value) { return value }
type Measure = int(tick)
Measure len = size(3bar)
print(1packet+1tick, floordiv(3bar,2tick), size(0), len)
print(rate_per(3channel,1bar), rate_per(3channel,1bar)*2channel)
print(0+4tick, 4tick+0, 4tick>0, 0<4tick, 0==0tick)
""", "49tick 18 0tick 36tick\n4rate 8tick\n4tick 4tick true true true\n")

    def test_dynamic_floor_and_nearest_ties_to_even(self):
        self.output("""show(int64(ms) t) {
    print(t.to(s, floor), t.to(s, round))
}
show(1500ms)
show(2500ms)
show(3500ms)
show(-1500ms)
show(-2500ms)
show(-3500ms)
show(0)
show(9223372036854775807ms)
show(-9223372036854775808ms)
""", """1s 2s
2s 2s
3s 4s
-2s -2s
-3s -2s
-4s -4s
0s 0s
9223372036854775s 9223372036854776s
-9223372036854776s -9223372036854776s
""")

    def test_wide_exact_rational_rounding_against_python(self):
        rng = random.Random(1849)
        for scalar in ("int64", "uint64"):
            lower, upper = (0, 1 << 64) if scalar == "uint64" else (-(1 << 63), 1 << 63)
            values = [0, 1, lower, upper - 1] + [rng.randrange(lower, upper) for _ in range(96)]
            n, d = (1 << 63) - 25, (1 << 63) - 13
            source = f"""unit tick
unit shorter = {n} tick
unit longer = {d} tick
show({scalar}(shorter) x) {{
    print(({scalar}) x.to(longer,floor), ({scalar}) x.to(longer,round))
}}
"""
            source += "".join(f"show({value}shorter)\n" for value in values)
            expected = "".join(f"{x*n//d} {round(Fraction(x*n,d))}\n" for x in values)
            with self.subTest(scalar=scalar):
                self.output(source, expected)

    def test_float_scales_keep_fractions_and_explicit_rounding(self):
        self.output("""show(double(ms) t) {
    print(t.to(s),t.to(s,floor),t.to(s,round))
}
show(1.25s)
show(-2.5s)
show(-0.0ms)
print(250.0ms+1.25s, 2.5kg*4, 4*2.5kg)
""", "1.25s 1.0s 1.0s\n-2.5s -3.0s -2.0s\n-0.0s -0.0s -0.0s\n1500.0ms 10.0kg 10.0kg\n")

    def test_exact_decimal_scales_and_compound_conversions(self):
        self.output("""unit inch = 0.0254m
unit foot = 12inch
unit yard = 3 foot
unit cell = 5.000e-3 m
unit speed = km/h
print(1inch==25400um, 1yard.to(um), 6cell.to(mm))
print(1foot.to(cm,floor),1foot.to(cm,round))
print(floordiv(10m,1s).to(km/h,round), (10m/1s).to(speed))
""", "true 914400um 30mm\n30cm 30cm\n36speed 36.0speed\n")

    def test_unit_changes_recheck_imported_calls_with_unchanged_function_tokens(self):
        units = self.work / "weights.q"
        self.source("""#from "weights.q" import tick, pack, extra
print(extra(2pack)+1tick)
""")
        for scale in (3, 7, 57, 3):
            units.write_text(f"""unit tick
unit pack = {scale} tick
extra(int(pack) n) {{ return n+2tick }}
""")
            first = self.command("run")
            self.assertEqual(first.stdout, f"{scale*2+3}tick\n".encode())
            self.assertEqual(self.command("run", "--no-cache").stdout, first.stdout)
            self.assertEqual(self.command("run").stdout, first.stdout)
        self.output("""#import "weights.q" as q
int(q.tick) a = 2q.pack
print(q.extra(2q.pack)+1q.tick, a, a.to(q.pack,floor))
""", "9tick 6tick 2pack\n")

    def test_private_and_incompatible_units_do_not_cross_file_boundaries(self):
        (self.work / "left.q").write_text("private unit token\nunit tick\n")
        (self.work / "right.q").write_text("unit tick\n")
        self.reject('#from "left.q" import token\nprint(3token)', "no public")
        self.reject('#import "left.q" as q\nprint(5q.token)', "private unit")
        self.reject('#import "left.q" as a\n#import "right.q" as b\nprint(5a.tick+6b.tick)', "incompatible units")
        self.reject('#from "left.q" import tick\nunit tick\n', "conflicts with import")

    def test_query_and_formatting_preserve_typed_facts(self):
        self.source("""unit tick
unit beat=256 tick
next(x){return x+1beat}
value=next(5tick)
start=clock.monotonic()
period=clock.monotonic()-start
print(value,period>=0)
""")
        def bindings():
            data = self.command("query", "--format=json", "select name,type from bindings").stdout
            return {row["name"]: row["type"] for row in json.loads(data)}

        types = bindings()
        self.assertEqual(types["value"], "int(tick)")
        self.assertEqual(types["start"], "Instant")
        self.assertEqual(types["period"], "Duration")
        self.command("fmt")
        formatted = self.path.read_text()
        self.assertIn("1beat", formatted)
        self.assertIn("5tick", formatted)
        self.assertEqual(types, bindings())
        self.command("fmt")
        self.assertEqual(self.path.read_text(), formatted)
        self.assertEqual(self.command("run").stdout, b"261tick true\n")

    def test_higher_order_arguments_collection_fields_and_formatting(self):
        self.output("""dataclass Timer { int(ms) wait }
twice(x) { return x+x }
duration(int(ms) wait) { return f"timeout={wait}" }
list(int(ms)) ts = [1s,2ms]
ts[1] += 2ms
print(ts, ts[0], twice(ts[1]), Timer(1s).wait)
print(twice(20kg), twice(2.5s), str(5ms), f"q={3kg}", duration(1s))
""", "[1000ms, 4ms] 1000ms 8ms 1000ms\n40kg 5.0s 5ms q=3kg timeout=1000ms\n")

    def test_points_and_displacements(self):
        self.source("""unit Offset = point(B)
next(int(Offset) start,int(B) amount) { return start + amount }
sim "epochs" {
    Instant start = clock.monotonic()
    Duration elapsed = 2h
    sleep(elapsed)
    end = clock.monotonic()
    assert elapsed == end-start
    assert end == start + elapsed
    assert end - elapsed == start
    assert elapsed + start == end
    assert next(8Offset,2KB) - 8Offset == 2000B
}
""")
        self.command("sim", "--check-determinism")

    def test_integer_parse_checks_suffix_and_signed_range(self):
        self.output("""read(str s) { return int(ms).parse(s) }
print(read("250ms"),read("-1ms"),read("+2ms"),Duration.parse("9ns"))
for value in ["", "ms", "1s", "25 ms", "ms25", "2147483648ms", "-2147483649ms"] {
    match read(value) { err(reason) => print(reason) }
}
""", "250ms -1ms 2ms 9ns\n" + "InvalidInteger\n"*7)

    def test_native_unit_scaling_passes_scalar_words(self):
        self.source("""
noinline floor_it(int64(ms) t) { return (int64)t.to(s,floor) }
noinline round_real(double(ms) t) { return (double)t.to(s,round) }
for i in [1500,-1500,2500,-2500] {
    print(floor_it(i*1ms),round_real(i*1.0ms))
}
""")
        self.assertEqual(self.command("run").stdout,b"1 2.0\n-2 -2.0\n2 2.0\n-3 -2.0\n")
        asm=self.command("build","--asm","--no-cache","--target=x86-64-v3").stdout
        self.assertIn(b"<rt_unit_scale_integer>",asm)
        self.assertIn(b"<rt_unit_scale_real>",asm)
        self.assertNotIn(b"<rt_unit_scale>",asm)
        self.source("""
noinline computed(int(ms) value) { return (value+500ms).to(s,floor) }
noinline computed_real(double(ms) value) { return (value+500.0ms).to(s,round) }
for n in [1750ms, -1750ms, 2500ms, -2500ms] {
    print(computed(n),computed_real(n))
}
""")
        expected=b"2s 2.0s\n-2s -1.0s\n3s 3.0s\n-2s -2.0s\n"
        for _ in range(3):
            self.assertEqual(self.command("run","--no-cache").stdout,expected)

    def test_quantity_helpers_keep_pinned_scalars_and_take_byte_spans(self):
        self.source("""
noinline scale(int n,int other) {
    edi int pinned=n
    r8d int keep=other
    int(ms) v=pinned*1ms
    return (int)v.to(s,floor)+pinned+keep
}
noinline parse_at(list(str) items,int n) { return int(ms).parse(items[n]) }
noinline work(int n) {
    items=["250ms","1s","-1500ms"]
    match parse_at(items,n) { ok(v)=>print(v) err(e)=>print(e) }
}
print(scale(1500,7),scale(-1500,7))
work(0)
work(1)
work(2)
""")
        expected=b"1508 -1495\n250ms\nInvalidInteger\n-1500ms\n"
        for target in ("v1", "v2", "v3"):
            with self.subTest(target=target):
                self.assertEqual(self.command("run", "--target="+target).stdout, expected)
                listing=self.command("build", "--target="+target, "--asm", "--no-cache").stdout
                self.assertIn(b"<rt_unit_scale_integer>", listing)
                self.assertIn(b"<rt_unit_parse_spans>", listing)
                for obsolete in (b"<rt_unit_scale>", b"<rt_unit_parse>", b"<rt_unit_parse_source>"):
                    self.assertNotIn(obsolete, listing)

    def test_native_quantity_parsing_whole_and_borrowed_strings(self):
        self.source("""
noinline read(tainted str input) { return int(ms).parse(input) }
line=read_line(stdin)
print(read(line),read(line[1:]),Duration.parse("9ns"))
""")
        self.assertEqual(self.command("run",stdin=b"+250ms\n").stdout,b"250ms 250ms 9ns\n")
        asm=self.command("build","--asm","--no-cache","--target=x86-64-v3").stdout
        self.assertIn(b"<rt_unit_parse_native>",asm)
        self.assertNotIn(b"<rt_unit_parse>",asm)
        self.source("""
noinline read(tainted str input) { return int(ms).parse(input) }
line=read_line(stdin)
print(read(line))
""")
        self.assertEqual(self.command("run",stdin=b"+250ms\n").stdout,b"250ms\n")
        asm=self.command("build","--asm","--no-cache","--target=x86-64-v3").stdout
        self.assertIn(b"<rt_unit_parse_whole>",asm)
        self.assertTextHelper(b"<rt_input_whole>",asm)
        self.assertNotIn(b"<rt_unit_parse>",asm)
        self.assertNotIn(b"<rt_copy>",asm)
        self.source("""
noinline parse(str input) { return int(ms).parse(input) }
print(parse("x250msx"[1:-1]),parse("x250msx"[1:-1]))
""")
        self.assertEqual(self.command("run").stdout,b"250ms 250ms\n")
        self.source("""
noinline parse(tainted str input) { return int8(ms).parse(input) }
line=read_line(stdin)
match parse(line) { err(e)=>print(e) ok(x)=>print(x) }
""")
        for value, output in ((b"127ms\n",b"127ms\n"),(b"-128ms\n",b"-128ms\n"),
                              (b"128ms\n",b"InvalidInteger\n"),(b"1s\n",b"InvalidInteger\n")):
            self.assertEqual(self.command("run",stdin=value).stdout,output)

    def test_aliases_keep_their_declared_suffix_without_shadowing_standard_units(self):
        self.output("""unit minute = 60s
unit byte = 8b
unit tick
unit count = tick
type Latency = int(ms)
type Samples = int(count)
Samples samples = 3tick
print(samples, Samples.parse("4count"), samples == 3tick)
print(1minute, 1min, 1minute.to(min), 1minute == 1min)
print(1byte, 1B, 1byte == 8b, int(byte).parse("7byte"))
print(Latency.parse("250ms"))
""", "3count 4count true\n1minute 1min 1min true\n1byte 1B true 7byte\n250ms\n")

    def test_forward_unit_types_are_resolved_once_and_cycles_are_bounded(self):
        self.output("""int(tick) panic(IntegerOverflow) ticks(int(pack) n) { return n }
print(ticks(3pack), ticks(0), 2truck.to(tick))
unit truck = 13 crate
unit pack = 7 tick
unit crate = 4 pack
unit tick
""", "21tick 0tick 728tick\n")
        self.reject("unit foo=foo", "cyclic unit")
        self.reject("unit foo=bar\nunit bar=baz\nunit baz=foo", "cyclic unit")
        self.reject("unit foo\nunit foo", "duplicate unit")
        aliases = "".join(f"unit quantity{x} = (((quantity{x+1})))\n" for x in range(500))
        self.reject(aliases + "unit quantity500", "too deeply nested")
        unrelated = "".join(f"unit quantity{x}\n" for x in range(500))
        self.output(unrelated + "print(1quantity0,2quantity499)", "1quantity0 2quantity499\n")

    def test_width_selection_accounts_for_exact_literal_conversions(self):
        self.output("""print(1d / 1ns, floordiv(1GiB,1b), 1d.to(ns))
print(sizeof(1ms),sizeof((int8(ms))5ms),sizeof(1.0s))
mut samples = [3ms, 1ms, 2ms]
samples.sort()
print(samples)
""", "86400000000000.0 8589934592 86400000000000ns\n4 1 8\n[1ms, 2ms, 3ms]\n")

    def test_literal_units_distinguish_numeric_prefixes_and_exponents(self):
        self.output("""unit eV
unit oz
print(3eV, 1e3eV, 4.5e-2eV, 0oz, 0o10oz, 0b10b)
""", "3eV 1000.0eV 0.045eV 0oz 8oz 2b\n")

    def test_time_aliases_preserve_taint_and_reject_implicit_trust(self):
        self.output("tainted Duration delay = 5ns\nprint(delay)", "5ns\n")
        self.reject("tainted Duration delay = 5ns\nDuration trusted = delay", "tainted input")
        self.reject("tainted Instant start = clock.monotonic()\nInstant trusted = start", "tainted input")
        self.reject("tainted int(ms) delay = 10ms\nint(s) wait = delay.to(s,round)", "tainted input")

    def test_checked_scale_overflow_is_not_wrapping(self):
        self.reject("int(ms) t=3000000s", "IntegerOverflow")
        self.fails("int(ms) panic(IntegerOverflow) wait(int(s) d) { return d }\nprint(wait(3000000s))", "IntegerOverflow")
        self.fails("int8(ms) panic(IntegerOverflow) small(int8(s) d) { return d }\nprint(small(1s))", "IntegerOverflow")
        self.output("int8(ms) panic(IntegerOverflow) small(int8(s) d) { return d }\nprint(small(0s))", "0ms\n")

    def test_bad_units_rejected_at_their_source(self):
        for source, message in [
            ("sleep(5)", "quantity"),
            ("t=5; sleep(t)", "requires a unit"),
            ("x=1s+1B", "incompatible units"),
            ("x=1s>1kg", "incompatible units"),
            ("x=1s + 3", "requires a unit"),
            ("x=0; print(1s==x)", "requires a unit"),
            ("int t=1s", "requires a unit"),
            ("int(s) t=3", "quantity"),
            ("int(s) t=1000ms", "requires .to"),
            ("x=1000ms.to(s)", "requires .to"),
            ("x=1000ms.to(s,truncate)", "floor or round"),
            ("x=1000ms.to(KB,round)", "incompatible units"),
            ("x=1s | 2s", "undefined for quantities"),
            ("print(clock.now()+clock.now())", "cannot add two points"),
            ("print(clock.now()*2)", "cannot multiply"),
            ("print(1s-clock.now())", "cannot subtract a point"),
            ("sleep(clock.now())", "point and displacement"),
            ("unit packet; unit packet", "duplicate unit"),
            ("unit wait = 0s", "positive"),
            ("unit fake = 2", "requires a dimension"),
            ("unit s = 1000m", "cannot redefine"),
            ("unit bad = m^128", "outside"),
            ("unit bad = s^2 / s^2", "requires a dimension"),
            ("unit huge = 18446744073709551615 * kg * 2", "scale exceeds"),
            ("unit huge = 1e300m", "scale exceeds"),
            ("unit tiny = 1e-300m", "scale exceeds"),
            ("unit zero = 0.000e-9m", "positive"),
            ("x=3ms; print(x._measure)", "private field"),
            ("x=1unknown", "unknown unit"),
            ("x=1foo; print(x)", "unknown unit"),
        ]:
            with self.subTest(source=source):
                self.reject(source, message)
