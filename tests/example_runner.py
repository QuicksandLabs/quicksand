import argparse
import difflib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from example_checks import Mismatch, directives, facts, instructions
from support import QS, ROOT

DIRECTORY = ROOT / "tests/examples"
TARGETS = {"x86-64", "aarch64", "riscv64", "rp2040", "msp430", "avr", "wasm32"}
FEATURES = {
    "alloc", "bounds", "calls", "checks", "copy", "db.read", "db.write", "dispatch", "effects",
    "inlining", "io.read", "io.write", "layout", "linear cleanup", "proofs", "stack", "thread.atomic",
    "thread.spawn", "vector", "view", "waitfree",
}
OUTPUTS = {
    "data/warehouse": "10\n-1\n6 10\n",
    "linear/booking": "booked 2 9\nreleased 2 10\npayment failed\n",
    "linear/deferred": "returned 1\nreturned 2\nreturned 3\n",
    "linked_list": "10\n20\n30\n30\n10\n",
    "graphics/pixel": "16744192 2121856\n",
    "parallel/tickets": "100 101 102\n",
    "geometry": "25 Point(x=6, y=11) Point(x=5, y=13)\n",
    "packets": "ping 5\nstart altitude\naltitude sum=11\nend\n",
    "shipping": "(bike, 125) (air, 145)\n(bike, 125) (air, 250)\n",
    "primes": "[2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47]\n",
    "text/count_lines": "3 3\n",
    "readings": "no samples\n",
    "analytics": "27 3.5\n0.0\n[4, -5, 2, 11, 7, 3]\n",
    "outcomes": "7\nabsent\nempty divisor\nIntegerOverflow\n-4\n",
    "parallel/batch": "0 0 0\n",
    "parallel/smoothing": "-2046 -1500 -954 16349373877\n",
    "callbacks": "20\n3\n2\n2\n12\n[false, false, true, true]\n14\n",
    "handlers": "43\n41 2\n(false, true) (false, true)\n",
}


def features(records):
    used = set()
    live = {r["subject"] for r in records if r["field"] == "reachable" and r["value"] == "yes"}
    for row in records:
        key, value = row["field"], row["value"]
        if row["subject"].startswith("instance ") and row["subject"] not in live:
            continue
        if key == "effects":
            used.add(key)
            used.update(value.split(", "))
        elif key.startswith("check "):
            used.add("checks")
            if key.startswith("check OutOfBounds "):
                used.add("bounds")
        elif key.startswith("call ") and not value.startswith("inactive "):
            used.add("calls")
            if value.startswith("inlined "):
                used.add("inlining")
            if value.startswith(("dynamic ", "CPU dispatch ")):
                used.add("dispatch")
        elif key.startswith("sequence "):
            used.add(value)
        elif key.startswith("proof "):
            used.add("proofs")
        elif key == "stack bound" and value != "unknown":
            used.add("stack")
        elif (key == "CPU features" or key.startswith("lowering #")) and "avx" in value.lower():
            used.add("vector")
        elif key in FEATURES:
            used.add(key)
    return used & FEATURES


def execute(command, work, compiler=False):
    env = dict(os.environ, XDG_CACHE_HOME=str(work / "cache"), XDG_STATE_HOME=str(work / "state"))
    result = subprocess.run(command, cwd=work, env=env, capture_output=True, input=b"", timeout=30)
    if result.returncode < 0 or (compiler and result.returncode) or any(
        marker in result.stderr for marker in (b"Sanitizer", b"runtime error:", b"storage imbalance")
    ):
        detail = result.stderr[:2000].decode(errors="replace")
        raise Mismatch(f"{command[0]} exited with {result.returncode}: {detail}")
    return result


def compare(path, result, update):
    output = path.with_suffix(".out")
    actual = result.stdout
    if result.returncode or actual.startswith(b"EXIT: "):
        actual = f"EXIT: {result.returncode}\n".encode() + actual
    if output.is_file():
        expected = output.read_bytes()
    elif path.is_relative_to(DIRECTORY) and (key := path.relative_to(DIRECTORY).with_suffix("").as_posix()) in OUTPUTS:
        expected = OUTPUTS[key].encode()
    elif update:
        expected = None
    else:
        raise Mismatch(f"missing {output.name}")
    if expected == actual and (not update or output.exists()):
        return
    previous = expected if output.exists() or not update else b""
    name = os.fsencode(output.name)
    patch = b"".join(difflib.diff_bytes(
        difflib.unified_diff, previous.splitlines(keepends=True), actual.splitlines(keepends=True),
        b"a/" + name, b"b/" + name,
    )).decode(errors="backslashreplace")
    if not update:
        raise Mismatch(f"unexpected output or exit status {result.returncode}\n{patch}")
    if output.is_symlink():
        raise Mismatch(f"refusing to update symlink {output.name}")
    print(patch or f"creating {output.name}", end="" if patch.endswith("\n") else "\n")
    with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as temp:
        pending = Path(temp.name)
        try:
            temp.write(actual)
            temp.close()
            pending.replace(output)
        finally:
            pending.unlink(missing_ok=True)


def emulator(target):
    if target == "x86-64":
        return os.environ.get("QS_QEMU")
    if configured := os.environ.get("QS_QEMU_" + target.upper()):
        return configured
    if host := os.environ.get("QS_QEMU"):
        sibling = Path(host).with_name("qemu-" + target)
        if sibling.is_file():
            return sibling
    return shutil.which("qemu-" + target)


def run_target(path, target, rules, work):
    program = work / target
    build = [QS, "build", path, "--no-cache", "-o", program]
    if target != "x86-64":
        build.append("--target=" + target)
    records = json.loads(execute([*build, "--build-record"], work, True).stdout)
    improvements = facts(rules, records)
    if any(rule.kind.startswith("CHECK") for rule in rules):
        image = program.read_bytes()
        listing = execute([*build, "--asm"], work, True).stdout.decode()
        if program.read_bytes() != image:
            raise Mismatch("listing build changed the executable")
        instructions(rules, listing)
    result = None
    if target == "x86-64":
        execute([QS, "test", path, "--no-cache"], work, True)
        result = execute([program], work)
    if qemu := emulator(target):
        emulated = execute([qemu, "-cpu", "max", program], work)
        if result and (emulated.returncode, emulated.stdout) != (result.returncode, result.stdout):
            raise Mismatch("output or exit status differs under QEMU")
        result = emulated
    if improvements:
        raise Mismatch("\n".join(improvements))
    return result, features(records)


def run(path, update=False):
    path = path.resolve()
    targets, rules = directives(path.read_text(encoding="utf-8"))
    unsupported = set(targets) - {"x86-64", "aarch64", "riscv64"}
    if unsupported:
        raise Mismatch("unsupported example targets: " + ", ".join(sorted(unsupported)))
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        used, result = set(), None
        for target in targets:
            selected = [rule for rule in rules if rule.target in (None, target)]
            try:
                current, found = run_target(path, target, selected, work)
                used.update(found)
                if current is None:
                    continue
                if result and (current.returncode, current.stdout) != (result.returncode, result.stdout):
                    raise Mismatch("output or exit status differs across targets")
                result = current
            except Mismatch as error:
                raise Mismatch(f"{target}: {error}") from error
        if result:
            compare(path, result, update)
        elif update:
            raise Mismatch("updating output requires an executable host or an emulator")
        return set(targets), used


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("paths", nargs="*", type=Path)
    parser.add_argument("--update", action="store_true")
    parser.add_argument("--coverage", action="store_true")
    args = parser.parse_args()
    paths = args.paths or sorted(DIRECTORY.rglob("*.q"))
    used, targets = set(), set()
    failed = 0
    for path in paths:
        try:
            built, exercised = run(path, args.update)
            used.update(exercised)
            targets.update(built)
        except (ValueError, OSError, subprocess.TimeoutExpired) as error:
            failed += 1
            print(f"{path}: {error}", file=sys.stderr)
    if args.coverage:
        print("Unexercised features:", ", ".join(sorted(FEATURES - used)) or "none")
        print("Unexercised targets:", ", ".join(sorted(TARGETS - targets)) or "none")
    print(f"{len(paths) - failed} passed, {failed} failed")
    return int(bool(failed) or not paths)


if __name__ == "__main__":
    sys.exit(main())
