import argparse
import os
import shutil
import statistics
import subprocess
import tempfile
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


def program(go, count, edit, text=False, list_mode=False, generator=False, view_list=False):
    text = text or view_list
    lines = ["package main"] if go else []
    qs_parameters = "int x, str text" if text else "int x"
    go_parameters = "x int32, text string" if text else "x int32"
    arguments = "x, text" if text else "x"
    decoration = "noinline " if text or list_mode else ""
    extra = " + int32(len(text))" if text and go else " + text.len()" if text else ""
    if list_mode:
        qs_parameters = "int x, list(int) values"
        go_parameters = "x int32, values []int32"
        arguments = "x, values"
        extra = " + int32(len(values)) + values[1]" if go else " + values.len() + values[1]"
    for i in range(count):
        if go and (text or list_mode):
            lines.append("//go:noinline")
        head = f"func f{i}({go_parameters}) int32" if go else f"{decoration}f{i}({qs_parameters})"
        number = i + (edit if i == 0 else 0)
        if generator:
            lines.extend([head + " {", f"    let g = (n+x for n in {number}..{number})", "    return g.next() ?? x", "}"])
        elif view_list:
            lines.extend([head + " {", '    parts=text.split(",")', "    int total=0",
                          "    for part in parts { total+=part.len() }", f"    return x + {number} + total", "}"])
        else: lines.extend([head + " {", f"    return x + {number}{extra}", "}"])
    groups = range(0, count, 64)
    for start in groups:
        if go and (text or list_mode):
            lines.append("//go:noinline")
        head = f"func g{start}({go_parameters}) int32" if go else f"{decoration}g{start}({qs_parameters})"
        lines.append(head + " {")
        lines.extend(f"    x = f{i}({arguments})" for i in range(start, min(count, start + 64)))
        lines.extend(["    return x", "}"])
    lines.append("func main() {" if go else "main() {")
    lines.append("    x := int32(0)" if go else "    x = 0")
    if text:
        lines.append('    text := "12"' if go else '    text = "12"')
    if list_mode:
        if go:
            lines.append("    values := []int32{1,3,5}")
        else:
            lines.extend(["    original = [1,2,3,4,5]", "    values = original[1:4]"])
    lines.extend(f"    x = g{i}({arguments})" for i in groups)
    lines.extend(["    println(x)" if go else "    print(x)", "}"])
    return "\n".join(lines) + "\n"


def timed_build(cmd, env, directory, binary, checksum):
    started = time.perf_counter_ns()
    process = subprocess.run(cmd, capture_output=True, cwd=directory, env=env, timeout=240)
    elapsed = (time.perf_counter_ns() - started) / 1e6
    if process.returncode:
        raise RuntimeError(process.stderr.decode(errors="replace"))
    run = subprocess.run([binary], capture_output=True, check=True, timeout=30)
    if run.stdout + run.stderr != f"{checksum}\n".encode():
        raise AssertionError((binary, run.stdout, run.stderr, checksum))
    return elapsed, binary.stat().st_size


def benchmark(options, workspace):
    target = f"v{options.level}"
    env = dict(os.environ, GOCACHE=str(workspace / "go-cache"), GOAMD64=target,
               GOENV="off", GOTOOLCHAIN="local", GOMAXPROCS=str(options.jobs), CGO_ENABLED="0",
               GOWORK="off", GOPROXY="off", GOFLAGS="", XDG_CACHE_HOME=str(workspace / "cache"),
               XDG_STATE_HOME=str(workspace / "state"))
    tools = [(str(Path(exe).resolve()), False) for exe in options.compiler or [ROOT / "qs"]]
    if options.go:
        go = shutil.which(options.go)
        if not go:
            raise FileNotFoundError(options.go)
        go = str(Path(go).resolve())
        tools.append((go, True))
        print(subprocess.check_output([go, "version"], env=env, text=True).strip())
        (workspace / "init.go").write_text("package main\nfunc main() {}\n")
        subprocess.run([go, "build", "-o", "warmup", "init.go"], cwd=workspace, env=env, check=True)
    samples = {tool: {stage: [] for stage in ("fresh", "edit", "unchanged", "direct")} for tool in tools}
    sizes = {}
    print(f"{options.jobs} workers, amd64 {target}, {options.count} leaf functions, {options.repeat} trials")
    print(f"{'compiler':<24} {'lines':>8} {'fresh ms':>11} {'edit ms':>11} {'unchanged ms':>14} {'direct ms':>11} {'bytes':>10}")
    original = options.count * (options.count - 1) // 2 + (2 if options.text or options.view_list else 6 if options.list_mode else 0) * options.count
    for trial in range(options.repeat):
        for index, tool in enumerate(tools if trial % 2 == 0 else reversed(tools)):
            compiler, go = tool
            folder = workspace / f"trial-{trial}-{index}"
            folder.mkdir()
            source = folder / ("main.go" if go else "main.q")
            output = folder / "out"
            flags = [] if go else [f"--target={target}", f"-j{options.jobs}"]
            build = [compiler, "build", *flags, "-o", str(output), source.name]
            for stage, offset in [("fresh", 0), ("edit", 1), ("unchanged", 1), ("direct", 1)]:
                if stage == "direct" and go:
                    continue
                update = trial * 2 + offset
                if stage in ("fresh", "edit"):
                    source.write_text(program(go, options.count, update, options.text, options.list_mode, options.generator, options.view_list))
                cmd = build + (["--no-cache"] if stage == "direct" else [])
                elapsed, size = timed_build(cmd, env, folder, output, original + update)
                samples[tool][stage].append(elapsed)
                sizes[tool] = size
    for tool, stages in samples.items():
        compiler, go = tool
        count = program(go, options.count, 0, options.text, options.list_mode, options.generator, options.view_list).count("\n")
        medians = [f"{statistics.median(rows):.2f}" if rows else "-" for rows in stages.values()]
        print(f"{Path(compiler).name:<24} {count:8} {medians[0]:>11} {medians[1]:>11} "
              f"{medians[2]:>14} {medians[3]:>11} {sizes[tool]:10}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", action="append")
    parser.add_argument("--go")
    shapes = parser.add_mutually_exclusive_group()
    shapes.add_argument("--text", action="store_true", help="compile a typed text forwarding call graph")
    shapes.add_argument("--list", dest="list_mode", action="store_true", help="compile a contiguous list slice forwarding call graph")
    shapes.add_argument("--generator", action="store_true", help="compile a scalar-capturing stored generator call graph")
    shapes.add_argument("--view-list", action="store_true", help="compile a split view list iteration call graph")
    parser.add_argument("--level", type=int, choices=(1, 2, 3), default=3)
    parser.add_argument("--count", type=int, default=10000)
    parser.add_argument("--repeat", type=int, default=5)
    parser.add_argument("-j", "--jobs", type=int, default=4)
    options = parser.parse_args()
    if (options.generator or options.view_list) and options.go:
        parser.error("--generator and --view-list are Quicksand-only compiler stress shapes")
    if not (1 <= options.jobs <= 256 and 1 <= options.count <= 50000 and 1 <= options.repeat <= 100):
        parser.error("use 1..256 jobs, 1..50000 functions and 1..100 trials")
    with tempfile.TemporaryDirectory() as path:
        benchmark(options, Path(path))


if __name__ == "__main__":
    main()
