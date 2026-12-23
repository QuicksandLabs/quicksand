"""Inventory algebraic results from successful compiler unit-test invocations.

This runs the normal test suite and separately replays supported analysis
commands in report-only mode. Synthetic entry functions and negative cases
are excluded, not counted as solved. Incompatible modes and report failures
are accounted for separately from inferred instances.
"""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from principal_inventory import ROOT, compare, parse_report

COMPLETE = re.compile(r"^inference report complete: (\d+) instances$", re.M)


def collect(directory):
    invocations = []
    for path in sorted(directory.glob("*.jsonl")):
        invocations.extend(json.loads(line) for line in path.read_text(encoding="utf-8").splitlines())
    rows, failures, skipped = [], [], []
    for report in sorted(invocations, key=lambda r: r["case"]):
        case = report["case"]
        if "skipped" in report:
            skipped.append({"case": case, "reason": report["skipped"], "args": report["args"]})
            continue
        complete = COMPLETE.findall(report.get("stdout", ""))
        if report.get("status") != 0 or not complete:
            failures.append({"case": case, "args": report["args"],
                             "error": report.get("error") or report.get("stderr") or
                                      "report-only analysis did not complete"})
            continue
        try:
            instances = parse_report(report["stdout"], case, lambda text: text)
            if len(instances) != sum(map(int, complete)):
                raise ValueError("reported instance count differs from parsed count")
            rows.extend(instances)
        except ValueError as error:
            failures.append({"case": case, "args": report["args"], "error": str(error)})
    counts = dict(Counter(row["status"] for row in rows))
    return {"cases": len(invocations) - len(skipped), "counts": counts, "instances": rows,
            "failures": failures, "skipped": skipped, "invocations": len(invocations)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "qs")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--json", type=Path, required=True)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--require-zero", action="store_true")
    args = parser.parse_args()
    if args.jobs < 1 or not args.compiler.is_file():
        parser.error("expected positive job count and compiler executable")
    with tempfile.TemporaryDirectory(prefix="qs-principal-tests-") as temp:
        env = dict(os.environ, QS=str(args.compiler.resolve()), QS_PRINCIPAL_TEST_REPORT_DIR=temp)
        artifacts = ROOT / "build" / "artifacts"
        if artifacts.is_file():
            env.setdefault("QS_IMAGE_TEST", str(artifacts))
        test = subprocess.run([sys.executable, "-B", str(ROOT / "tests" / "run_tests.py"),
                               "--jobs", str(args.jobs)], cwd=ROOT, env=env)
        report = collect(Path(temp))
    report["test_status"] = test.returncode
    print(f"{report['cases'] - len(report['failures'])}/{report['cases']} analysis replays completed; "
          f"{len(report['skipped'])} excluded; {report['counts']}")
    gaps = Counter(row["gap"].split(": ", 1)[-1] if row["gap"] else "unreported reason"
                   for row in report["instances"] if row["status"] == "fallback")
    for reason, count in gaps.most_common():
        print(f"{count:4} {reason}")
    for failure in report["failures"]:
        print(f"report failed {failure['case']}: {failure['error']}")
    regression = False
    if args.baseline:
        delta = compare(json.loads(args.baseline.read_text()), report)
        report["comparison"] = delta
        regression = any(delta[name] for name in ("new_fallbacks", "missing_instances",
                         "changed_representations", "new_failures"))
        for name, items in delta.items():
            print(f"{name}: {len(items)}")
    args.json.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    return int(test.returncode != 0 or not report["cases"] or regression or bool(report["failures"]) or
               (args.require_zero and report["counts"].get("fallback", 0) != 0))


if __name__ == "__main__":
    raise SystemExit(main())
