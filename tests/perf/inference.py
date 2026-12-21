import argparse
from pathlib import Path
import random
import statistics
import subprocess
import tempfile
import time


def workloads(scale):
    return {
        "repeated scalar calls": "id(x) { return x }\n" +
        "\n".join(f"print(id({n}))" for n in range(900 * scale)),
        "runtime branch": "pick(flag, a, b) { return a if flag else b }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(500 * scale)),
        "record projections": "get(row) { return row.id }\n" +
        "\n".join(f"class Item{n} {{ int id; bool valid }}\nprint(get(Item{n}({n}, true)))"
                  for n in range(min(48 * scale, 60))),
        "chains of named calls": "id(x) { return x }\n" +
        "\n".join(f"relay{n}(x) {{ return id(id(x)) }}\nprint(relay{n}({n}))"
                  for n in range(180 * scale)),
        "immutable local bindings": "pick(flag, a, b) { let x = a if flag else b; let y = x; return y }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(500 * scale)),
        "many distinct functions": "\n".join(f"choose{n}(flag, a, b) {{ return a if flag else b }}\n"
                                               f"print(choose{n}(true, {n}, {n + 1}))"
                                               for n in range(180 * scale)),
    }


def compare(qs, work, repeats, scale):
    rng = random.Random(781991)
    source = work / "main.q"
    for name, text in workloads(scale).items():
        source.write_text(text + "\n")
        times = ([], [])
        images = {}
        for trial in range(repeats + 3):
            order = [0, 1]
            rng.shuffle(order)
            for mode in order:
                options = [] if mode else ["--legacy-inference"]
                image = work / f"image-{mode}"
                start = time.monotonic_ns()
                result = subprocess.run([qs, "build", "--no-cache", "-j1", *options, source, "-o", image],
                                        cwd=work, capture_output=True, timeout=60)
                elapsed = (time.monotonic_ns() - start) / 1e6
                if result.returncode:
                    raise SystemExit(result.stderr.decode())
                output = image.read_bytes()
                if mode not in images:
                    images[mode] = output
                elif output != images[mode]:
                    raise SystemExit(f"{name}: non-deterministic artifact in mode {mode}")
                if trial >= 3:
                    times[mode].append(elapsed)
        if images[0] != images[1]:
            raise SystemExit(f"{name}: executable bytes differ between inference modes")
        before, after = (statistics.median(t) for t in times)
        ranges = " / ".join(f"{min(t):.2f}–{max(t):.2f}" for t in times)
        print(f"{name}: {before:.2f} → {after:.2f} ms ({(after / before - 1) * 100:+.1f}%), "
              f"range {ranges} ms, {len(images[0])} identical bytes")


def main():
    cli = argparse.ArgumentParser(description="Compare old and default inference on the same host")
    cli.add_argument("--qs", type=Path, default=Path(__file__).resolve().parents[2] / "qs")
    cli.add_argument("--repeats", type=int, default=11)
    cli.add_argument("--scale", type=int, choices=(1, 2, 4), default=1)
    args = cli.parse_args()
    if not 3 <= args.repeats <= 100:
        cli.error("--repeats must be 3 through 100")
    with tempfile.TemporaryDirectory(prefix="qs-inference-", dir="/tmp") as name:
        compare(args.qs.resolve(), Path(name), args.repeats, args.scale)


if __name__ == "__main__":
    main()
