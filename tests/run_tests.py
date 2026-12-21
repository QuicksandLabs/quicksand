import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TESTS = Path(__file__).resolve().parent


def manifest(suite):
    if isinstance(suite, unittest.TestSuite):
        return [test for item in suite for test in manifest(item)]
    return [suite.id()]


def assign(modules, jobs):
    bins = [[] for _ in range(min(jobs, len(modules)))]
    sizes = [0] * len(bins)
    for i in sorted(range(len(modules)), key=lambda i: (-modules[i].countTestCases(), i)):
        worker = sizes.index(min(sizes))
        bins[worker].append(i)
        sizes[worker] += modules[i].countTestCases()
    return [sorted(indices) for indices in bins]


def worker(suite, selection, report):
    modules = list(suite)
    selected = unittest.TestSuite(modules[int(i)] for i in selection.split(","))
    planned = manifest(selected)
    result = unittest.TextTestRunner().run(selected)
    report.write_text(json.dumps([planned, result.testsRun, len(result.skipped)]), encoding="utf-8")
    return int(not result.wasSuccessful())


def parallel(suite, jobs):
    start = time.monotonic()
    modules = list(suite)
    bins = assign(modules, jobs)
    ran = skipped = 0
    failed = False
    with tempfile.TemporaryDirectory() as directory:
        reports = [Path(directory) / f"{i}.json" for i in range(len(bins))]

        def invoke(i):
            selection = ",".join(str(j) for j in bins[i])
            scratch = Path(directory) / f"worker-{i}"
            scratch.mkdir()
            env = dict(os.environ, TMPDIR=str(scratch), XDG_CACHE_HOME=str(scratch / "cache"),
                       XDG_STATE_HOME=str(scratch / "state"))
            return subprocess.run([sys.executable, "-B", __file__, "--worker", selection, "--report", str(reports[i])],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)

        with ThreadPoolExecutor(max_workers=len(bins)) as pool:
            results = list(pool.map(invoke, range(len(bins))))

        for i, process in enumerate(results):
            print(f"Worker {i + 1}/{len(bins)}")
            print(process.stdout, end="")
            failed |= process.returncode != 0
            if not reports[i].is_file():
                print(f"Worker {i + 1} did not report results", file=sys.stderr)
                failed = True
                continue
            ids, attempted, skips = json.loads(reports[i].read_text(encoding="utf-8"))
            expected = [test for j in bins[i] for test in manifest(modules[j])]
            if ids != expected:
                print(f"Worker {i + 1} did not discover its assigned tests", file=sys.stderr)
                failed = True
            ran += attempted
            skipped += skips

    print(f"Ran {ran} tests in {time.monotonic() - start:.3f}s")
    print("FAILED" if failed else f"OK (skipped={skipped})" if skipped else "OK")
    return int(failed)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--worker", help=argparse.SUPPRESS)
    parser.add_argument("--report", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--shard", help="run only part INDEX/COUNT of the modules, balanced by test count")
    args = parser.parse_args()
    if args.jobs < 1 or (args.worker is not None and args.report is None):
        parser.error("positive job count and worker report path required")
    shard = None
    if args.shard is not None:
        index, _, count = args.shard.partition("/")
        if not index.isdigit() or not count.isdigit() or int(index) >= int(count):
            parser.error("shard must be INDEX/COUNT with 0 <= INDEX < COUNT")
        shard = int(index), int(count)
    suite = unittest.TestLoader().discover(str(TESTS))
    if not suite.countTestCases():
        print("No tests discovered", file=sys.stderr)
        return 1
    if args.worker is not None:
        return worker(suite, args.worker, args.report)
    if shard is not None:
        modules = list(suite)
        bins = assign(modules, shard[1])
        selected = bins[shard[0]] if shard[0] < len(bins) else []
        part = unittest.TestSuite(modules[i] for i in selected)
        print(f"Shard {shard[0]}/{shard[1]}: {part.countTestCases()} tests", flush=True)
        return int(not unittest.TextTestRunner().run(part).wasSuccessful())
    if args.jobs == 1:
        return int(not unittest.TextTestRunner().run(suite).wasSuccessful())
    return parallel(suite, args.jobs)


if __name__ == "__main__":
    sys.exit(main())
