"""Comparable end-to-end fixed-window and borrowed-rest arithmetic on Linux x86-64.

All programs consume a positive decimal count on stdin and return the same
checksum. The assembly implementation covers this bounded workload, not the
general language or its input/error facilities. Go's initial compilation
includes a cold standard-library cache; subsequent builds reuse that cache.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parent / "languages"


def expected(count, workload="fixed_borrow"):
    if workload == "rest_borrow":
        return f"{count*(count+1)+3*count}\n".encode()
    blocks, tail = divmod(count, 256)
    return f"{6 * (blocks * 32640 + tail * (tail + 1) // 2) + 11 * count}\n".encode()


def build(commands, env):
    start = time.perf_counter_ns()
    for command in commands:
        result = subprocess.run(command, env=env, capture_output=True, timeout=180)
        if result.returncode:
            raise RuntimeError((command, result.stderr.decode(errors="replace")))
    return (time.perf_counter_ns() - start) / 1e6


def run_image(image, count, workload="fixed_borrow"):
    start = time.perf_counter_ns()
    result = subprocess.run([image], input=f"{count}\n".encode(), capture_output=True, timeout=30)
    elapsed = (time.perf_counter_ns() - start) / 1e6
    if result.returncode or result.stdout != expected(count, workload) or result.stderr:
        raise AssertionError((image, count, result.returncode, result.stdout, result.stderr))
    return elapsed


def peak_rss(timer, image, count, log, workload="fixed_borrow"):
    if not timer:
        return None
    result = subprocess.run([timer, "-f", "%M", "-o", log, image], input=f"{count}\n".encode(),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True, timeout=30)
    if result.stdout != expected(count, workload) or result.stderr:
        raise AssertionError((image, count, result.stdout, result.stderr))
    value = int(log.read_text())
    return value or None


def compiler_specs(args, work):
    specs = {}
    workload = getattr(args, "workload", "fixed_borrow")
    env = dict(os.environ, XDG_CACHE_HOME=str(work / "qs-cache"), XDG_STATE_HOME=str(work / "qs-state"))
    for j, compiler in enumerate(args.compiler):
        name = "quicksand" if not j else f"quicksand-{j + 1}"
        image = work / name
        base = [compiler.resolve(), "build", "--target=v3", HERE / f"{workload}.q", "-o", image]
        specs[name] = (image, [[*base, "--no-cache"]], [base], env)
    if args.rustc:
        image = work / "rust"
        command = [args.rustc.resolve(), "-O", "-C", "panic=abort", "-C", "overflow-checks=yes",
                   "-C", "strip=symbols", "-C", "target-cpu=x86-64-v3", HERE / f"{workload}.rs", "-o", image]
        specs["rust"] = (image, [command], [command], env)
    if args.go:
        image = work / "go"
        go_env = dict(env, CGO_ENABLED="0", GOOS="linux", GOARCH="amd64", GOAMD64="v3",
                      GOTOOLCHAIN="local", GO111MODULE="off", GOCACHE=str(work / "go-cache"),
                      GOPROXY="off", GOSUMDB="off")
        command = [args.go.resolve(), "build", "-trimpath", "-ldflags=-s -w", "-o", image, HERE / f"{workload}.go"]
        specs["go"] = (image, [command], [command], go_env)
    if args.assembly:
        image, obj = work / "assembly", work / "assembly.o"
        commands = [["as", "--64", HERE / f"{workload}.S", "-o", obj],
                    ["ld", "-s", "--build-id=none", "-z", "noexecstack", "-z", "noseparate-code", obj, "-o", image]]
        specs["assembly"] = (image, commands, commands, env)
    return specs


def compare(args, work):
    specs = compiler_specs(args, work)
    workload = getattr(args, "workload", "fixed_borrow")
    reports = {}
    for name, (image, cold, warm, env) in specs.items():
        first = build(cold, env)
        data = image.read_bytes()
        times = []
        for _ in range(args.compile_repeat):
            times.append(build(warm, env))
            if image.read_bytes() != data:
                raise AssertionError((name, "nondeterministic cold/warm binary"))
        for n in (1, 255, 256, 257):
            run_image(image, n, workload)
        reports[name] = {"binary_bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                         "first_build_ms": first, "repeat_build_ms": times, "runs": {},
                         "first_commands": [[str(arg) for arg in command] for command in cold],
                         "repeat_commands": [[str(arg) for arg in command] for command in warm]}
        print(f"{name:14} {len(data):8d} bytes  first {first:9.2f} ms  "
              f"repeat {statistics.median(times):9.2f} ms", flush=True)
    rng = random.Random(91278)
    timer = args.time or shutil.which("time")
    for n in args.size:
        timings = {name: [] for name in specs}
        for trial in range(args.repeat + 2):
            order = list(specs)
            rng.shuffle(order)
            for name in order:
                elapsed = run_image(specs[name][0], n, workload)
                if trial >= 2:
                    timings[name].append(elapsed)
        for name, times in timings.items():
            rss = peak_rss(timer, specs[name][0], n, work / "rss", workload)
            reports[name]["runs"][str(n)] = {"runtime_ms": times, "peak_rss_kib": rss}
            print(f"{n:9d} {name:14} {statistics.median(times):8.3f} ms "
                  f"{'-' if rss is None else rss} KiB RSS", flush=True)
    versions = {}
    for name, command in (("rust", [args.rustc, "--version"]), ("go", [args.go, "version"]),
                          ("as", ["as", "--version"] if args.assembly else [])):
        if command and command[0]:
            versions[name] = subprocess.check_output(command, text=True, stderr=subprocess.STDOUT).splitlines()[0]
    result = {"platform": platform.platform(), "machine": platform.machine(), "cpus": os.cpu_count(),
              "tool_versions": versions,
              "target": "x86-64-v3", "workload": workload, "size": args.size, "reports": reports}
    if args.json:
        args.json.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--workload", choices=("fixed_borrow", "rest_borrow"), default="fixed_borrow")
    cli.add_argument("--compiler", action="append", type=Path, default=[],
                     help="Quicksand compiler (repeat to compare revisions)")
    cli.add_argument("--rustc", type=Path)
    cli.add_argument("--go", type=Path)
    cli.add_argument("--assembly", action="store_true")
    cli.add_argument("--size", type=int, action="append")
    cli.add_argument("--repeat", type=int, default=9)
    cli.add_argument("--compile-repeat", type=int, default=3)
    cli.add_argument("--time", type=Path, help="GNU time path, if not installed on PATH")
    cli.add_argument("--json", type=Path)
    args = cli.parse_args()
    if not args.compiler:
        args.compiler = [HERE.parents[2] / "qs"]
    args.size = args.size or [2_000_000, 8_000_000]
    if args.repeat < 1 or args.compile_repeat < 1 or not all(1 <= n <= 16_000_000 for n in args.size):
        cli.error("positive repeat counts and 1..16000000 elements required")
    with tempfile.TemporaryDirectory() as folder:
        compare(args, Path(folder))
