"""Inventory solved and fallback result representations by concrete instance.

This is intentionally separate from the result gate: a green inventory
command does not mean that the principal solver covers the whole language.
"""
import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
REPORT = re.compile(r"^(.*): (algebraic|recursive seed|checked) result (.*)$")
IDENTITY = "  inference instance: "
GAP = "  inference gap: "


def parse_report(text, case, normalize):
    rows = []
    current = None
    for line in text.splitlines():
        match = REPORT.fullmatch(line)
        if match:
            _, mode, result = match.groups()
            current = {"case": case, "result": result,
                       "status": "fallback" if mode == "checked" else "algebraic",
                       "identity": None, "gap": None}
            rows.append(current)
        elif current is not None and line.startswith(IDENTITY):
            current["identity"] = normalize(line[len(IDENTITY):])
        elif current is not None and line.startswith(GAP):
            gap = normalize(line[len(GAP):])
            current["gap"] = gap
            if gap == "explicitly declared result, not inferred":
                current["status"] = "declared"
    if any(row["identity"] is None for row in rows):
        raise ValueError("compiler did not emit stable instance identities")
    return rows


def generated_cases():
    sys.path.insert(0, str(ROOT / "tests" / "perf"))
    from inference import (workloads, composite_recursion_workloads,
                           callable_contract_workloads, table_contract_workloads,
                           membership_contract_workloads)
    cases = dict(workloads(1))
    for name, texts in composite_recursion_workloads(1).items():
        cases[name] = texts[1]
    for suite in (callable_contract_workloads, table_contract_workloads, membership_contract_workloads):
        for name, (_, text) in suite(1).items():
            cases[name] = text
    return cases


def check_case(compiler, entry):
    case, path, folder = entry

    def normalize(text):
        if folder:
            text = text.replace(str(folder) + "/", "<generated>/")
        return text.replace(str(ROOT) + "/", "")

    try:
        run = subprocess.run(
            [str(compiler), "lower", "--inference-all", "--no-cache", "--target=x86-64-v3", "-j1", str(path)],
            cwd=folder or ROOT, capture_output=True, text=True, timeout=90,
        )
        if run.returncode:
            return [], {"case": case, "error": normalize(run.stderr.strip())}
        return parse_report(run.stdout, case, normalize), None
    except (subprocess.TimeoutExpired, ValueError) as exc:
        return [], {"case": case, "error": str(exc)}


def compare(old, new):
    def index(report):
        entries = defaultdict(list)
        for row in report["instances"]:
            entries[(row["case"], row["identity"])].append(row)
        return entries

    before, after = index(old), index(new)
    added_fallbacks, missing, changed, reason_changes, resolved = [], [], [], [], []
    for key in sorted(before.keys() | after.keys()):
        earlier, later = before.get(key, []), after.get(key, [])
        old_fail = sum(row["status"] == "fallback" for row in earlier)
        new_fail = [row for row in later if row["status"] == "fallback"]
        if len(new_fail) > old_fail:
            added_fallbacks.extend(new_fail[old_fail:])
        if old_fail and len(new_fail) < old_fail and later:
            resolved.append({"case": key[0], "identity": key[1],
                             "before": old_fail, "after": len(new_fail)})
        if old_fail and new_fail:
            old_reasons = sorted(row["gap"] or "" for row in earlier if row["status"] == "fallback")
            new_reasons = sorted(row["gap"] or "" for row in new_fail)
            if old_reasons != new_reasons:
                reason_changes.append({"case": key[0], "identity": key[1],
                                       "before": old_reasons, "after": new_reasons})
        if len(later) < len(earlier):
            missing.append({"case": key[0], "identity": key[1],
                            "before": len(earlier), "after": len(later)})
        if earlier and later and sorted(row["result"] for row in earlier) != sorted(row["result"] for row in later):
            changed.append({"case": key[0], "identity": key[1],
                            "before": sorted(row["result"] for row in earlier),
                            "after": sorted(row["result"] for row in later)})
    previous_failures = {row["case"] for row in old["failures"]}
    new_failures = [row for row in new["failures"] if row["case"] not in previous_failures]
    return {"new_fallbacks": added_fallbacks, "missing_instances": missing,
            "changed_representations": changed, "new_failures": new_failures,
            "changed_gap_reasons": reason_changes, "resolved_fallbacks": resolved}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "qs")
    parser.add_argument("--generated", action="store_true", help="include the generated inference corpus")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--json", type=Path, help="save identified instance rows")
    parser.add_argument("--baseline", type=Path, help="fail on added fallbacks, disappeared instances or new errors")
    parser.add_argument("--require-zero", action="store_true", help="fail if any inferred result still falls back")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    compiler = args.compiler.resolve()
    if not compiler.is_file():
        parser.error("compiler not found")
    entries = [(str(path.relative_to(ROOT)), path, None)
               for path in sorted((ROOT / "tests" / "examples").rglob("*.q"))]
    with tempfile.TemporaryDirectory(prefix="qs-principal-inventory-") as directory:
        if args.generated:
            for index, (name, source) in enumerate(generated_cases().items()):
                folder = Path(directory) / str(index)
                folder.mkdir()
                path = folder / "main.q"
                path.write_text(source + "\n")
                (folder / "helper.q").write_text("select(flag, a, b) { return a if flag else b }\n")
                entries.append(("generated/" + name, path, folder))
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            results = list(pool.map(lambda item: check_case(compiler, item), entries))
    rows = sorted((row for items, _ in results for row in items),
                  key=lambda row: (row["case"], row["identity"], row["result"], row["status"]))
    failures = [failure for _, failure in results if failure]
    counts = dict(Counter(row["status"] for row in rows))
    report = {"cases": len(entries), "counts": counts, "instances": rows, "failures": failures}
    print(f"{len(entries)-len(failures)}/{len(entries)} cases checked; {counts}")
    for row in rows:
        if row["status"] == "fallback":
            print(f"fallback {row['case']}: {row['identity']} -> {row['result']}: {row['gap']}")
    for failure in failures:
        print(f"failed {failure['case']}: {failure['error']}")
    regression = False
    if args.baseline:
        delta = compare(json.loads(args.baseline.read_text()), report)
        report["comparison"] = delta
        for label, items in delta.items():
            print(f"{label}: {len(items)}")
            for item in items:
                print(json.dumps(item, ensure_ascii=False))
        regression = any(delta[label] for label in (
            "new_fallbacks", "missing_instances", "changed_representations", "new_failures"))
    if args.json:
        args.json.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    return int(regression or bool(failures) or (args.require_zero and counts.get("fallback", 0) != 0))


if __name__ == "__main__":
    raise SystemExit(main())
