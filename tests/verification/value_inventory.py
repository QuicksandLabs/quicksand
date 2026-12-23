import argparse
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
LEXICAL = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
VALUE_TOKENS = ("Value", "SLOT_SIZE")
OWNERSHIP_TOKENS = ("retain_reference", "drop_reference", "exclusive_owner", "reference_count", "SHARED_REFERENCES")


def inventory(root, tokens=VALUE_TOKENS):
    pattern = re.compile(r"\b(" + "|".join(map(re.escape, tokens)) + r")\b")
    rows = {}
    for directory in ("src", "runtime"):
        for path in sorted((root / directory).rglob("*")):
            if path.suffix not in (".c", ".h", ".S") or not path.is_file():
                continue
            code = LEXICAL.sub(" ", path.read_text(encoding="utf-8"))
            count = dict.fromkeys(tokens, 0)
            for match in pattern.finditer(code):
                count[match[1]] += 1
            if any(count.values()):
                rows[str(path.relative_to(root))] = count
    totals = {name: sum(row[name] for row in rows.values()) for name in tokens}
    return {"files": rows, "totals": totals}


def main():
    parser = argparse.ArgumentParser(description="Inventory surviving generic runtime descriptor tokens")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--require-zero", action="store_true")
    parser.add_argument("--ownership", action="store_true", help="audit implicit allocation reference-counting operations")
    args = parser.parse_args()
    tokens = OWNERSHIP_TOKENS if args.ownership else VALUE_TOKENS
    report = inventory(args.root, tokens)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print("Production source token counts, not a reachability or correctness proof")
        for name, row in report["files"].items():
            print(f"{name:<40} " + "  ".join(f"{token} {row[token]:4}" for token in tokens))
        print(f"{len(report['files'])} files; " + "; ".join(f"{report['totals'][token]} {token} tokens" for token in tokens))
    return int(args.require_zero and any(report["totals"].values()))


if __name__ == "__main__":
    raise SystemExit(main())
