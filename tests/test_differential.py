import math
import random
import struct

from support import CompilerCase


def integer_cases(rng, width, signed):
    start = -(1 << (width - 1)) if signed else 0
    stop = start + (1 << width)
    special = [start, start + 1, 0, 1, width - 1, width, width + 1, stop - 2, stop - 1]
    if signed:
        special += [-1, -2]
    yield from ((a, b) for a in special for b in special)
    for _ in range(60):
        yield rng.randrange(start, stop), rng.randrange(start, stop)


def evaluate(op, a, b, width, signed, wrap):
    if op in ("floordiv", "%") and b == 0:
        return "DivisionByZero"
    if op in ("<<", ">>"):
        if not wrap and not 0 <= b < width:
            return "InvalidShift"
        b %= width
    operations = {
        "+": lambda: a + b,
        "-": lambda: a - b,
        "*": lambda: a * b,
        "floordiv": lambda: a // b,
        "%": lambda: a % b,
        "<<": lambda: a << b,
        ">>": lambda: a >> b,
        "^": lambda: a ^ b,
        "&": lambda: a & b,
        "|": lambda: a | b,
        "~": lambda: ~a,
        "neg": lambda: -a,
    }
    n = operations[op]()
    start = -(1 << (width - 1)) if signed else 0
    if wrap or op == "~":
        return (n - start) % (1 << width) + start
    if not start <= n < start + (1 << width):
        return "IntegerOverflow"
    return n


class Differential(CompilerCase):
    def test_native_integer_operations(self):
        rng = random.Random(144)
        for width in [8, 16, 32, 64]:
            for signed in [True, False]:
                for wrap in [True, False]:
                    ty = f"{'wrap ' if wrap else ''}{'' if signed else 'u'}int{width}"
                    lines = [f"check({ty} a, {ty} b) {{"]
                    ops = ["+", "-", "*", "floordiv", "%", "<<", ">>", "^", "&", "|", "~", "neg"]
                    for op in ops:
                        expr = {"floordiv": "floordiv(a, b)", "~": "~a", "neg": "-a"}.get(op, f"a {op} b")
                        lines.append("match " + expr + " { ok(x) => print(x) panic(p) => print(p) }")
                    lines.append("print(a < b, a <= b, a > b, a >= b, a != b, a == b) }")
                    expected = []
                    for a, b in integer_cases(rng, width, signed):
                        lines.append(f"check({a}, {b})")
                        expected.extend(str(evaluate(op, a, b, width, signed, wrap)) for op in ops)
                        expected.append(" ".join(map(str, [a < b, a <= b, a > b, a >= b, a != b, a == b])).lower())
                    with self.subTest(type=ty):
                        self.output("\n".join(lines), "\n".join(expected) + "\n")

    def test_native_float_operations(self):
        rng = random.Random(556)
        lines = ["""
sample(double a, double b) {
    print(floordiv(a, b), a % b, a / b)
}
"""]
        values = [-0.0, 0.0, 5e-324, 1e-320, 1e-308, -0.1, 1.0, -7.0, 2.0, 1.7976931348623157e308]
        pairs = [(a, b) for a in values for b in values if b != 0]
        for _ in range(150):
            a, b = struct.unpack("dd", rng.randbytes(16))
            if b and math.isfinite(a) and math.isfinite(b):
                pairs.append((a, b))
        expected = []
        for a, b in pairs:
            quotient = a / b
            floor = float(math.floor(quotient)) if quotient and math.isfinite(quotient) else quotient
            expected.append(f"{floor!r} {a % b!r} {quotient!r}")
            lines.append(f"sample({a!r}, {b!r})")
        self.output("\n".join(lines), "\n".join(expected) + "\n")

    def test_list_machine(self):
        for seed in [11, 253, 997, 1001]:
            rng = random.Random(seed)
            seq = []
            source = ["list(int) xs = []"]
            output = []
            for _ in range(160):
                op = rng.choice(["append", "insert", "pop", "mutate", "sort", "reverse", "slice", "extend"])
                if not seq or op == "append":
                    n = rng.randrange(-10000, 10000)
                    seq.append(n)
                    source.append(f"xs.append({n})")
                elif op == "insert":
                    n = rng.randrange(-10000, 10000)
                    pos = rng.randrange(-len(seq), len(seq) + 1)
                    seq.insert(pos, n)
                    source.append(f"xs.insert({pos}, {n})")
                elif op == "pop":
                    pos = rng.randrange(-len(seq), len(seq))
                    output.append(str(seq.pop(pos)))
                    source.append(f"print(xs.pop({pos}))")
                elif op == "mutate":
                    pos = rng.randrange(-len(seq), len(seq))
                    seq[pos] += 7
                    source.append(f"xs[{pos}] += 7")
                elif op == "sort":
                    seq.sort()
                    source.append("xs.sort()")
                elif op == "reverse":
                    seq.reverse()
                    source.append("xs.reverse()")
                elif op == "slice":
                    start = rng.randrange(0, len(seq) + 1)
                    stop = rng.randrange(start, len(seq) + 1)
                    seq = seq[start:stop]
                    source.append(f"xs = xs[{start}:{stop}]")
                else:
                    seq.extend(seq[:3])
                    source.append("xs.extend(xs[:3])")
                output.append(str(seq))
                source.append("print(xs)")
            self.output("\n".join(source), "\n".join(output) + "\n")
