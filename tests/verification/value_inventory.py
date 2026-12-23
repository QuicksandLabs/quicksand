import argparse
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
LEXICAL = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
LEGACY = re.compile(r'\b(Value|SLOT_SIZE)\b')


def inventory(root):
    rows = {}
    for directory in ("src", "runtime"):
        for path in sorted((root / directory).rglob("*")):
            if path.suffix not in (".c", ".h", ".S") or not path.is_file():
                continue
            code = LEXICAL.sub(" ", path.read_text(encoding="utf-8"))
            count = {"Value": 0, "SLOT_SIZE": 0}
            for match in LEGACY.finditer(code):
                count[match[1]] += 1
            if any(count.values()):
                rows[str(path.relative_to(root))] = count
    totals = {name: sum(row[name] for row in rows.values()) for name in ("Value", "SLOT_SIZE")}
    return {"files": rows, "totals": totals}


def main():
    parser = argparse.ArgumentParser(description="Inventory surviving generic runtime descriptor tokens")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--require-zero", action="store_true")
    args = parser.parse_args()
    report = inventory(args.root)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print("Production source token counts, not a reachability or correctness proof")
        for name, row in report["files"].items():
            print(f"{name:<40} Value {row['Value']:4}  SLOT_SIZE {row['SLOT_SIZE']:4}")
        print(f"{len(report['files'])} files; {report['totals']['Value']} Value tokens; "
              f"{report['totals']['SLOT_SIZE']} generic slot-size tokens")
    return int(args.require_zero and any(report["totals"].values()))


if __name__ == "__main__":
    raise SystemExit(main())
