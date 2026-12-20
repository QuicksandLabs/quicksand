import ctypes
import random
import re

from support import CompilerCase


class LayoutTests(CompilerCase):
    def test_reorder_keeps_source_semantics(self):
        code = """struct Mixed { int8 tag; int64 total; int8 status }
reorder struct _Small { int8 tag; int64 total; int8 status }
a = Mixed(2, 44, 9)
b = _Small(2, 44, 9)
print(sizeof(Mixed), sizeof(_Small), a.tag, b.total, b.tag, b.status, b)"""
        self.output(code, "24 16 2 44 2 9 _Small(tag=2, total=44, status=9)\n")
        report = self.command("layout").stdout.decode()
        small, mixed = report.split("struct Mixed")
        self.assertIn("struct _Small reordered   16 bytes   alignment 8   padding 6", small)
        self.assertIn("total int64   offset 0   size 8", small)
        self.assertIn("tag int8   offset 8", small)
        self.assertIn("status int8   offset 9", small)
        self.assertIn("24 bytes   alignment 8   padding 14", mixed)
        self.assertIn("total int64   offset 8", mixed)
        self.assertIn("status int8   offset 16", mixed)
        hints = self.command("hints", "mem").stdout
        self.assertIn(b"Mixed   24 bytes, 16 with field order total, tag, status", hints)
        self.assertEqual(hints.count(b"with field order"), 1)

    def test_reorder_visibility_and_kinds(self):
        self.reject("reorder struct Exported { int x }", "file-local")
        for kind in ["class", "union", "dataclass"]:
            self.reject(f"reorder {kind} _A {{ int x }}", "requires a struct")
        self.output("""private reorder struct Data { bool busy; int64 stamp; bool active }
print(sizeof(Data))""", "16\n")
        self.output("""reorder struct _Empty {}
print(sizeof(_Empty))""", "1\n")

    def test_nested_span_and_vector_alignment(self):
        self.source("""struct A { int8 tag; int64 total; int8 status }
struct B { A row; str text; int64 stamp; uint8 flag }
print(sizeof(B), alignof(B))
struct Vec { int8 label; float16 data; int8 phase }
""")
        report = self.command("layout", "--cpu=zen5").stdout
        self.assertIn(b"struct B   72 bytes   alignment 8   padding 7   line 0..1", report)
        self.assertIn(b"flag uint8   offset 64   size 1   line 1", report)
        self.assertIn(b"struct Vec   192 bytes   alignment 64   padding 126   line 0..2", report)
        self.assertIn(b"data float16   offset 64   size 64   line 1", report)
        self.assertNotIn(b"field order", report)

    def test_tagged_union_payloads(self):
        self.output("""union Kind { Tri(int n); Quad(int64 q) }
union Shape { Circle(int radius); Poly(Kind k) }
packed union Tiny { First(int64 a); Other() }
int8 union Signed { Neg() = -5; Pos(uint8 n) = 7 }
print(sizeof(Kind), sizeof(Shape), sizeof(Tiny), sizeof(Signed))""", "16 16 9 2\n")
        report = self.command("layout").stdout
        self.assertIn(b"union Shape   16 bytes   alignment 8   padding 7", report)
        self.assertIn(b"Poly   tag 2   merged 1 low bits   offset 8   size 8", report)
        self.assertIn(b"union Tiny packed   9 bytes   alignment 1   padding 0", report)
        self.assertIn(b"a int64   offset 1   size 8", report)
        self.assertIn(b"Neg   tag -5   offset 1   size 0", report)

    def test_results_and_tuples(self):
        self.source("""int? get(bool yes) { if yes { return 8 }; return none }
int panic twice(int n) { return n * 2 }
print(get(false) ?? 0, twice(8))
(int lo, int hi) bounds(int a, int b) { return (lo = a, hi = b) }
p = bounds(5, 8)
print(p, (1, 2))""")
        report = self.command("layout").stdout
        self.assertIn(b"result get   int   8 bytes   alignment 4   padding 3", report)
        self.assertIn(b"tag uint8   offset 0   size 1", report)
        self.assertIn(b"result twice   int   8 bytes   alignment 4   padding 2", report)
        self.assertIn(b"panic   tag base 0xc000   offset 4", report)
        self.assertIn(b"tuple (int lo, int hi)   8 bytes   alignment 4", report)
        self.assertIn(b"hi int   offset 4   size 4", report)
        self.assertIn(b".1 int   offset 4   size 4", report)

    def test_contiguous_values_and_swiss_groups(self):
        self.source("""dict(str,int) d = {"x":1, "y":2}
f = FlatDict(int, int)()
f[8] = 11
print(d["x"], f.get(8) ?? 0)
a = [1,2,3]
print(a)""")
        for target, width in [(1, "16 byte SSE2"), (2, "16 byte SSE2"), (3, "32 byte AVX2"), (4, "64 byte AVX512BW")]:
            report = self.command("layout", f"--target=v{target}").stdout.decode()
            self.assertIn("stride 4", report)
            self.assertEqual(report.count(f"load limit 7/8   {width} groups"), 2)
            self.assertIn("keys 32 bytes   values 4 bytes   positions 4 bytes", report)
            self.assertIn("initial capacity 8   payload 448 bytes   heap block 512 bytes", report)
            self.assertIn("deleted markers 0%", report)
        self.source("""d = {i:i for i in 1..50}
d.pop(4)
print(d.len(), d[5])""")
        self.assertIn(b"deleted markers input dependent", self.command("layout").stdout)

    def test_order_hints_consider_aliases_and_escapes(self):
        positive = 'd = {"a":1,"b":2}\nprint(d["a"])'
        self.source(positive)
        self.assertIn(b"consider FlatDict", self.command("hints", "mem").stdout)
        for suffix in ["print(d)", "print(d.keys())", "e=d\nprint(e.values())", "for k in d { print(k) }",
                       "show(x) { print(x) }\nshow(d)"]:
            self.source(positive + "\n" + suffix)
            self.assertNotIn(b"consider FlatDict", self.command("hints", "mem").stdout, suffix)

    def test_random_layouts_match_c_abi(self):
        kinds = [
            ("uint8", ctypes.c_uint8), ("int16", ctypes.c_int16), ("int", ctypes.c_int32),
            ("int64", ctypes.c_int64), ("double", ctypes.c_double), ("float", ctypes.c_float),
        ]
        rng = random.Random(4167821)
        program, expects = [], {}
        for j in range(160):
            name = f"_Record{j}"
            fields = [rng.choice(kinds) for _ in range(rng.randrange(1, 26))]
            reorder = j % 2
            decl = "; ".join(f"{t} x{i}" for i, (t, _) in enumerate(fields))
            program.append(f"{'reorder ' if reorder else ''}struct {name} {{ {decl} }}")
            raw = [(f"x{i}", t) for i, (_, t) in enumerate(fields)]
            if reorder:
                raw.sort(key=lambda entry: -ctypes.alignment(entry[1]))
            expects[name] = type(name, (ctypes.Structure,), {"_fields_": raw})
        self.source("\n".join(program))
        report = self.command("layout", "-j8").stdout
        self.assertEqual(self.command("layout", "-j1", "--no-cache").stdout, report)
        parts = report.decode().split("struct ")[1:]
        self.assertEqual(len(parts), len(expects))
        for part in parts:
            name = part.split()[0]
            expected = expects[name]
            size = ctypes.sizeof(expected)
            padding = size - sum(ctypes.sizeof(t) for _, t in expected._fields_)
            self.assertIn(f"{size} bytes   alignment {ctypes.alignment(expected)}   padding {padding}", part)
            offsets = re.findall(r"  (x\d+) \w+ +offset (\d+) +size (\d+)", part)
            self.assertEqual(len(offsets), len(expected._fields_))
            for field, offset, width in offsets:
                descriptor = getattr(expected, field)
                self.assertEqual((int(offset), int(width)), (descriptor.offset, descriptor.size))
