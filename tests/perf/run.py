import argparse
import os
import shutil
import statistics
import subprocess
import tempfile
import time
from pathlib import Path


HERE = Path(__file__).resolve().parent
TASKS = ("compute", "grow + sum", "clone + extend", "sort", "traverse x16")
SEED = 23941


def signed(x):
    return (x + 2**31) % 2**32 - 2**31


def reference(count, tasks):
    seed = SEED
    total = mix = 0
    ordered = [] if 3 in tasks else None
    for _ in range(count):
        seed = signed(seed * 1664525 + 1013904223)
        mix ^= seed
        total += seed
        if ordered is not None:
            ordered.append(seed)
    values = [mix, signed(total), signed(total * 2), None, signed(total * 16)]
    if ordered is not None:
        ordered.sort()
        values[3] = f"{ordered[0]} {ordered[count // 2]} {ordered[-1]}"
    return {task: f"{values[task]}\n".encode() for task in tasks}


def measure(binary, data):
    start = time.perf_counter_ns()
    with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        proc.stdin.write(data)
        proc.stdin.close()
        out = proc.stdout.read()
        _, status, usage = os.wait4(proc.pid, 0)
        proc.returncode = os.waitstatus_to_exitcode(status)
        if proc.returncode:
            raise RuntimeError(f"{binary} returned {proc.returncode}")
    return out, (time.perf_counter_ns() - start) / 1e6, usage.ru_minflt


def peak_memory(binary, data, expected):
    timer = shutil.which("time")
    if not timer:
        return "-"
    measurement = subprocess.run([timer, "-f", "%M", binary], input=data, capture_output=True, check=True)
    if measurement.stdout != expected:
        raise AssertionError((binary, measurement.stdout, expected))
    return str(int(measurement.stderr))


def run(args, directory):
    binaries = {}
    tasks = args.task or range(len(TASKS))
    answers = reference(args.size, tasks)
    target = "x86-64" if args.level == 1 else f"x86-64-v{args.level}"
    print(f"amd64 v{args.level}, {args.size} elements, {args.repeat} trials")
    for compiler in args.compiler or [HERE.parents[1] / "qs"]:
        dest = directory / f"vector-{len(binaries)}"
        subprocess.run([compiler, "build", "--no-cache", f"--target=v{args.level}",
                        HERE / "vector.q", "-o", dest], check=True)
        name = Path(compiler).name
        if name in binaries:
            name += f"-{len(binaries)}"
        binaries[name] = dest
    if args.rustc:
        print(subprocess.check_output([args.rustc, "--version"], text=True).strip())
        options = ["-O", "-C", "panic=abort", "-C", "strip=symbols", "-C", f"target-cpu={target}"]
        for name in ["rustc", "rustc-scalar"] if args.rust_scalar else ["rustc"]:
            if name == "rustc-scalar":
                options.extend(["-C", "no-vectorize-loops", "-C", "no-vectorize-slp"])
            dest = directory / name
            subprocess.run([args.rustc, *options, HERE / "vector.rs", "-o", dest], check=True)
            binaries[name] = dest
    for name, binary in binaries.items():
        print(f"{name} {binary.stat().st_size} bytes")
    print(f"{'task':<16} {'compiler':<16} {'median ms':>10} {'max RSS KiB':>12} {'minor faults':>13}")
    for index, task in enumerate(TASKS):
        if index not in tasks:
            continue
        data = f"{index}\n{args.size}\n{SEED}\n".encode()
        expected = answers[index]
        results = {name: [] for name in binaries}
        for trial in range(args.repeat + 1):
            order = list(binaries.items())
            if trial % 2:
                order.reverse()
            for name, binary in order:
                out, elapsed, faults = measure(binary, data)
                if expected != out:
                    raise AssertionError((task, name, out, expected))
                if trial:
                    results[name].append((elapsed, faults))
        for name, runs in results.items():
            times, faults = zip(*runs)
            memory = peak_memory(binaries[name], data, expected)
            print(f"{task:<16} {name:<16} {statistics.median(times):10.3f} {memory:>12} "
                  f"{statistics.median(faults):13.0f}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", action="append")
    parser.add_argument("--rustc")
    parser.add_argument("--rust-scalar", action="store_true",
                        help="also run Rust with loop and SLP vectorization disabled")
    parser.add_argument("--level", type=int, choices=(1, 2, 3), default=3)
    parser.add_argument("--size", type=int, default=1000000)
    parser.add_argument("--repeat", type=int, default=7)
    parser.add_argument("--task", type=int, action="append", choices=range(len(TASKS)))
    options = parser.parse_args()
    if options.repeat < 1 or not 1 <= options.size < 2**31:
        parser.error("size must fit a positive int32 and repeat count must be positive")
    if options.rust_scalar and not options.rustc:
        parser.error("--rust-scalar requires --rustc")
    with tempfile.TemporaryDirectory() as tmp:
        run(options, Path(tmp))
