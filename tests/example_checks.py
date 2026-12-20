import re
from typing import Optional
from collections import defaultdict
from dataclasses import dataclass


class Mismatch(ValueError):
    pass


@dataclass(frozen=True)
class Directive:
    kind: str
    target: Optional[str]
    text: str
    line: int

    def error(self, message):
        return Mismatch(f"line {self.line}, {self.kind}: {self.text} ({message})")


def comments(source):
    scopes = []
    block = 0
    for number, line in enumerate(source.split("\n"), 1):
        i = 0
        while i < len(line):
            pair = line[i:i + 2]
            if block:
                block += (pair == "/*") - (pair == "*/")
                i += 2 if pair in ("/*", "*/") else 1
            elif scopes and scopes[-1] != "}":
                end, interpolated = scopes[-1]
                if line[i] == "\\" or (interpolated and pair in ("{{", "}}")):
                    i += 2
                elif line.startswith(end, i):
                    i += len(end)
                    scopes.pop()
                else:
                    if interpolated and line[i] == "{":
                        scopes.append("}")
                    i += 1
            elif pair == "//":
                yield number, line[i + 2:].strip()
                break
            elif pair == "/*":
                block = 1
                i += 2
            elif line[i] in "\"'":
                end = '"""' if line.startswith('"""', i) else line[i]
                scopes.append((end, i > 0 and line[i - 1] == "f"))
                i += len(end)
            else:
                if scopes and line[i] == "{":
                    scopes.append("}")
                elif scopes and line[i] == "}":
                    scopes.pop()
                i += 1


def directives(source):
    targets = []
    rules = []
    for line, text in comments(source):
        if not text.startswith(("CHECK", "EXPECT", "TARGET")):
            continue
        match = re.fullmatch(r"(TARGETS|EXPECT|CHECK(?:-FN|-NEXT|-NOT)?)(?:\s+([\w.-]+))?:\s*(.+)", text)
        if not match:
            raise Mismatch(f"line {line}: invalid directive {text!r}")
        kind, target, body = match.groups()
        if target and not kind.startswith("CHECK"):
            raise Mismatch(f"line {line}: only a CHECK can select a target")
        if kind == "TARGETS":
            if targets:
                raise Mismatch(f"line {line}: duplicate TARGETS")
            targets = body.split()
            if len(set(targets)) != len(targets) or any(not re.fullmatch(r"[\w.-]+", t) for t in targets):
                raise Mismatch(f"line {line}: invalid TARGETS")
        else:
            rules.append(Directive(kind, target, body, line))
    if not targets:
        raise Mismatch("missing TARGETS directive")
    for rule in rules:
        if rule.target and rule.target not in targets:
            raise rule.error("target not in TARGETS")
    for target in targets:
        if not any(r.kind != "CHECK-FN" and r.target in (None, target) for r in rules):
            raise Mismatch(f"no expectations for {target}")
    return targets, rules


def pattern(rule, values):
    tokens = []
    captures = set()
    text = rule.text
    at = 0
    while at < len(text):
        if text.startswith("{{", at):
            end = re.search(r"(?<!\\)}}(?!})", text[at + 2:])
            if not end:
                raise rule.error("unterminated regex")
            tokens.append("(?:" + text[at + 2:at + 2 + end.start()] + ")")
            at += 2 + end.end()
        elif text.startswith("[[", at):
            end = re.search(r"(?<!\\)]](?!])", text[at + 2:])
            if not end:
                raise rule.error("unterminated capture")
            name, separator, expr = text[at + 2:at + 2 + end.start()].partition(":")
            if not re.fullmatch(r"[a-zA-Z_]\w*", name):
                raise rule.error("invalid capture name")
            if separator:
                if rule.kind == "CHECK-NOT" or not expr or name in captures:
                    raise rule.error("invalid capture definition")
                if expr.startswith("{{") and expr.endswith("}}"):
                    expr = expr[2:-2]
                tokens.append(f"(?P<{name}>{expr})")
                captures.add(name)
            elif name in captures:
                tokens.append(f"(?P={name})")
            elif name in values:
                tokens.append(re.escape(values[name]))
            else:
                raise rule.error(f"unknown capture {name}")
            at += 2 + end.end()
        elif text[at].isspace():
            tokens.append(r"\s+")
            while at < len(text) and text[at].isspace():
                at += 1
        else:
            tokens.append(re.escape(text[at]))
            at += 1
    try:
        return re.compile("".join(tokens))
    except re.error as error:
        raise rule.error(str(error)) from error


def instructions(rules, listing):
    lines = []
    regions = defaultdict(list)
    active = None
    for raw in listing.splitlines():
        if raw.endswith(":"):
            active = [len(lines), len(lines)]
            regions[raw[:-1]].append(active)
            continue
        line = re.sub(r"^[0-9a-fA-F]{8,16}\s+[0-9a-fA-F]+\s+", "", raw).strip()
        if line and not line.startswith("db "):
            lines.append(line)
            if active is not None:
                active[1] = len(lines)
    cursor, limit = 0, len(lines)
    previous = False
    values = {}
    forbidden = []

    def exclude(stop):
        for rule, regex in forbidden:
            for pos in range(cursor, stop):
                if regex.search(lines[pos]):
                    raise rule.error("unexpected " + lines[pos])
        forbidden.clear()

    for rule in rules:
        if rule.kind == "EXPECT":
            continue
        if rule.kind == "CHECK-FN":
            exclude(limit)
            regions_named = regions[rule.text]
            if len(regions_named) != 1:
                raise rule.error(f"found {len(regions_named)} functions")
            cursor, limit = regions_named[0]
            previous = False
            values.clear()
            continue
        regex = pattern(rule, values)
        if rule.kind == "CHECK-NOT":
            forbidden.append((rule, regex))
            continue
        stop = limit
        if rule.kind == "CHECK-NEXT":
            if not previous:
                raise rule.error("missing previous match")
            stop = min(limit, cursor + 1)
        for index in range(cursor, stop):
            found = regex.search(lines[index])
            if found:
                exclude(index)
                values.update({k: v for k, v in found.groupdict().items() if v is not None})
                cursor = index + 1
                previous = True
                break
        else:
            detail = lines[cursor] if cursor < limit else "end of scope"
            raise rule.error("no match starting at " + detail)
    exclude(limit)


def function_name(symbol):
    return symbol.rsplit("::", 1)[-1].split("(", 1)[0]


def expectations(rule):
    name, colon, body = rule.text.partition(":")
    if not colon or not name.strip():
        raise rule.error("expected function: facts")
    depth = 0
    start = 0
    for i, c in enumerate(body + ","):
        depth += (c == "(") - (c == ")")
        if depth < 0:
            raise rule.error("unbalanced parentheses")
        if not depth and c == ",":
            fact = body[start:i].strip()
            if not fact:
                raise rule.error("empty fact")
            yield name.strip(), fact
            start = i + 1
    if depth:
        raise rule.error("unbalanced parentheses")


def entries(fields, key):
    return [v for k, v in fields.items() if k.startswith(key + " #")]


def evaluate(rule, fact, fields, calls, declaration):
    negative = fact.startswith("no ")
    positive = fact.removeprefix("no ")
    if positive == "alloc":
        present = "allocation" in fields or "alloc" in fields["effects"].split(", ")
    elif positive.endswith(" check"):
        label = positive.removesuffix(" check")
        aliases = {"bounds": "OutOfBounds", "overflow": "IntegerOverflow", "division": "DivisionByZero"}
        reason = aliases.get(label, label)
        key = "check " + reason
        if reason not in aliases.values() and not entries(fields, key):
            raise rule.error(f"unrecorded check {reason}")
        present = any(value.startswith("retained") for value in entries(fields, key))
    elif match := re.fullmatch(r"(not )?inlined into (\S+)", fact):
        sites = calls.get(match[2])
        if not sites:
            raise rule.error(f"no active call from {match[2]}")
        if match[1]:
            if any(sites):
                return "inlined into " + match[2]
            return None
        if not all(sites):
            raise rule.error("call was retained")
        return None
    elif match := re.fullmatch(r"(stack|frame)\s*<=\s*([0-9]+)", fact):
        size = fields["frame" if match[1] == "frame" else "stack bound"]
        if not size.endswith(" bytes") or int(size.split()[0]) > int(match[2]):
            raise rule.error("recorded " + size)
        return None
    elif match := re.fullmatch(r"effects\(([^()]+)\)", fact):
        wanted = {v.strip() for v in match[1].split(",")}
        actual = set(fields["effects"].split(", "))
        if actual == {"pure"}:
            actual = {"none"}
        if wanted != actual:
            if "none" not in wanted and (actual < wanted or actual == {"none"}):
                return "effects(" + ", ".join(sorted(actual)) + ")"
            raise rule.error("recorded " + fields["effects"])
        return None
    elif fact in ("view", "copy"):
        kinds = entries(fields, "sequence")
        if fact == "copy" and set(kinds) == {"view"}:
            return "view"
        if set(kinds) != {fact}:
            raise rule.error("recorded " + (", ".join(kinds) or "no slices"))
        return None
    elif fact.startswith("owner "):
        routes = entries(fields, "database route")
        if not routes or not all(", " + fact + " via " in route for route in routes):
            raise rule.error("recorded " + (", ".join(routes) or "no routes"))
        return None
    elif fact == "waitfree":
        if declaration.get("waitfree") != "required":
            raise rule.error("missing waitfree constraint")
        return None
    else:
        raise rule.error("unknown fact " + fact)
    if present and negative:
        raise rule.error("retained " + positive)
    if not present and not negative:
        return "no " + positive
    return None


def facts(rules, records):
    declarations = defaultdict(dict)
    instances = defaultdict(dict)
    for row in records:
        kind, _, symbol = row["subject"].partition(" ")
        if kind in ("function", "instance"):
            group = instances if kind == "instance" else declarations
            group[symbol][row["field"]] = row["value"]
    callers = defaultdict(lambda: defaultdict(list))
    live = defaultdict(list)
    for symbol, fields in instances.items():
        if fields["reachable"] == "yes":
            name = function_name(symbol)
            live[name].append(symbol)
            for call in entries(fields, "call"):
                kind, _, callee = call.partition(" ")
                if kind in ("inlined", "direct"):
                    callers[callee][name].append(kind == "inlined")
    changes = []
    for rule in rules:
        if rule.kind != "EXPECT":
            continue
        for name, fact in expectations(rule):
            if not live[name]:
                raise rule.error(f"no reachable instance of {name}")
            for symbol in live[name]:
                declaration = symbol.rsplit("::", 1)[0] + "::" + name
                improved = evaluate(rule, fact, instances[symbol], callers[symbol], declarations[declaration])
                if improved:
                    changes.append(f"line {rule.line}, {symbol}: improved {fact} to {improved}")
    return changes
