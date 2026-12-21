import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
COMPILER = ROOT / "qs"

WITNESSES = """
namespace Quicksand

set_option maxRecDepth 8192
set_option maxHeartbeats 1000000

theorem twoFortyTwo : (fn_twice_1 #[number 42] successfulWrites 12).result =
    some (.ok (number 84)) := by rfl

theorem overflows : (fn_twice_1 #[number 2147483647] successfulWrites 12).result =
    some (.panic (reason "IntegerOverflow")) := by rfl

theorem outOfFuel : (fn_twice_1 #[number 42] successfulWrites 1).result = none := by rfl

end Quicksand
"""

CASES = (
    ('print("Hello, world!")', None, 1),
    ("main() { return 126 }", None, 1),
    ("""f(int64 x, int64 n) { return (x << n) + (x >> n) }
print(f(-42,3), f(121,5))""", None, 1),
    ("""f(int64 n, int64 d) { return floordiv(n, d) }
print(f(-9223372036854775808,-3), f(9223372036854775807,-2))""", None, 1),
    ("main() { print(42); return err(\"failed\") }", None, 1),
    ("main() { return none }", None, 1),
    ("""sum(int n) {
    int total = 0
    for i in 0..n { total += i }
    return total
}
print(sum(12))""", None, 1),
    ("""calc(int x, int y) { return (int8)(x*y + (x-y) - -y) }
print(calc(-7,2), calc(9,-3))""", None, 1),
    ("""int absolute(int n) prove ensures result >= 0 {
    if n < 0 { return 0 }
    return n
}
print(absolute(-7))""", "absolute", 32),
    ("""both(int64 n, int64 d) {
    if d == 0 { return none }
    return floordiv(n,d) + n%d
}""", "both", 32),
    ("narrow(int n) { return (uint8)n }", "narrow", 32),
    ("add(wrap int8 n) { return n+120 }", "add", 32),
    ("shift(uint64 n) { return n << 2 }", "shift", 32),
    ("fold(int8 n) { return sum(x for x in 1..(int)n if x > 2) }\nprint(fold(5))", "fold", 32),
    ("flip(bool value) { if value {return 0};return 1 }", "flip", 2),
    ("check(int n) requires n > 0 ensures result >= 0 { return floordiv(n,2) }", "check", 32),
)


def run(work, *args, fail=False):
    env = dict(os.environ, XDG_CACHE_HOME=str(work / "cache"), XDG_STATE_HOME=str(work / "state"))
    result = subprocess.run(args, capture_output=True, cwd=work, env=env, timeout=90, text=True)
    if result.returncode != int(fail):
        raise RuntimeError(f"{args} exited {result.returncode}\n{result.stdout[:1024]}\n{result.stderr[:1024]}")
    return result.stdout + result.stderr if fail else result.stdout


def replay(work):
    entry = work / "main.q"
    entry.write_text("twice(int x) { return x + x }\nprint(twice(42), twice(-2))\n")
    original = run(work, COMPILER, "lean", "--export")
    run(work, COMPILER, "lean", "--check")
    model = work / "Replay.lean"
    model.write_text(original + WITNESSES)
    run(work, "lean", "-DwarningAsError=true", model)
    weakened = original.replace("x ≤ 42", "x ≤ 2147483647")
    if weakened == original:
        raise RuntimeError("Expected a range premise for twice")
    model.write_text(weakened)
    message = run(work, "lean", "-DwarningAsError=true", model, fail=True)
    if "omega" not in message or "error:" not in message:
        raise RuntimeError(f"Expected rejection of an unsafe interval\n{message[:1024]}")
    entry.write_text("""int f(int x) prove ensures result == x {
    if x == 123456789 { prove assert x == 123456789 }
    if x != x { prove assert false }
    return x
}
print(f(5))
""")
    output = run(work, COMPILER, "lean", "--vacuity", "f")
    for message in ("32 inputs", "unobserved", "unreachable by control flow", "observed true"):
        if message not in output:
            raise RuntimeError(output)
    entry.write_text("f(int x) requires x>0 ensures result>=0 { return x }\nprint(f(1))\n")
    output = run(work, COMPILER, "lean", "--vacuity", "f")
    if "observed both outcomes" not in output or "observed true" not in output:
        raise RuntimeError(output)
    entry.write_text("f(int x) { return floordiv(x, -2) }\nprint(f(-13))\n")
    for arch, label in (("aarch64", "armv8.2-a"), ("riscv64", "rv64gc")):
        if os.environ.get("QS_QEMU_" + arch.upper()) or shutil.which("qemu-" + arch):
            output = run(work, COMPILER, "lean", "--conform", "f", "--target=" + arch)
            if f"Lean and {label} execution agree on 32 inputs" not in output:
                raise RuntimeError(output)
    entry.write_text("lemma empty(int x) requires x < x ensures false {by omega}\n")
    output = run(work, COMPILER, "lean", "--vacuity", "empty")
    if "premises never satisfied in sampled inputs" not in output or "observed true" in output:
        raise RuntimeError(output)
    entry.write_text("lemma positive(int x) requires x>0 ensures x>0 {have x>=0 by omega; by auto}\n")
    output = run(work, COMPILER, "lean", "--vacuity", "positive")
    if output.count("observed true") != 2 or "never satisfied" in output or "observed both" in output:
        raise RuntimeError(output)
    entry.write_text("f(int8 x) { assert (int)x+(int)x != 1 by omega; return x }\nprint(f(1), f(-6))\n")
    proof = run(work, COMPILER, "lean", "--export", "f")
    if proof.count("apply linearCut") < 3:
        raise RuntimeError("Missing Quartz integer cuts")
    model.write_text(proof)
    run(work, "lean", "-DwarningAsError=true", model)
    changed = proof.replace("(-2) * x0 ≤ -1", "(-2) * x0 ≤ 0")
    if changed == proof:
        raise RuntimeError("Expected an odd integer proof obligation")
    model.write_text(changed)
    rejection = run(work, "lean", "-DwarningAsError=true", model, fail=True)
    if "error:" not in rejection or "omega" not in rejection:
        raise RuntimeError(rejection)
    for source, name, count in CASES:
        entry.write_text(source + "\n")
        arguments = [COMPILER, "lean", "--conform", "--no-cache"]
        if name:
            arguments.append(name)
        output = run(work, *arguments)
        expected = f"{name or 'main'}: Lean and native execution agree on {count} input"
        if output.strip() != expected + ("s" if count != 1 else ""):
            raise RuntimeError(output)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        replay(Path(directory))
