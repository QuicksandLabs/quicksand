"""Kernel-check concrete final ELF bytes against a narrow Rattle model predicate.

This is not full C16 evidence. It kernel-checks a conditional model program
theorem for literal and closed checked arithmetic exits, canonical positive-int
noinline identity and checked increment calls, signed-int binary addition,
subtraction, multiplication and conditional minimum/maximum calls. The theorems assume a valid loaded state, one or
three mapped private stack words, passed syscalls and a passive world.
Compiler correctness and other executions/source constructs remain open.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
MODEL = "3237c1496bb7566637d2bacf51c67d8c984d4e56"
VERSION = "4.33.1"
LEAN_COMMIT = "819816b2e0a3bf405af45ae5c7af2491d8f5bee6"
TARGETS = ("x86-64-v1", "x86-64-v2", "x86-64-v3", "x86-64-v4")
PROOF_MODULES = ("RattleFinal", "RattleExecution", "RattleExitPlan", "RattleArithmetic",
                 "RattleCallRules", "RattleCallPlan", "RattleIdentity", "RattleUnaryPlan",
                 "RattleIncrementRules", "RattleIncrement", "RattleBinarySum", "RattleBranchRules", "RattleChoose", "RattleSignedSum")
SOURCE = re.compile(rb"main\(\) \{ return (-?(?:0|[1-9][0-9]*)) \}\n?")


def source_literal(source):
    match = SOURCE.fullmatch(source)
    if match is None:
        raise ValueError("unsupported source: requires a single literal main return")
    # Bound conversion and match the current default int literal range.
    if len(match[1]) > 11:
        raise ValueError("unsupported integer")
    value = int(match[1])
    if not -(1 << 31) <= value < (1 << 31):
        raise ValueError("unsupported integer")
    return value


EXPR_PREFIX = b"main() { return "
EXPR_SUFFIX = b" }"
INT_TOKEN = re.compile(rb"-?(?:0|[1-9][0-9]*)")
OPS = {b" + ": "add", b" - ": "sub", b" * ": "mul"}


IDENTITY_SOURCE = re.compile(rb"noinline id\(int x\) \{ return x \}\nmain\(\) \{ return id\(([1-9][0-9]{0,9})\) \}\n?")


def source_identity(source):
    """Find a witness for the canonical positive-int noinline identity call.
    The Lean predicate independently checks the exact source bytes and range."""
    match = IDENTITY_SOURCE.fullmatch(source)
    if not match:
        raise ValueError("unsupported identity call source")
    n = int(match[1])
    if not 0 < n < (1 << 31):
        raise ValueError("identity input outside positive int range")
    return n


INCREMENT_SOURCE = re.compile(rb"noinline inc\(int x\) \{ return x\+1 \}\nmain\(\) \{ return inc\(([1-9][0-9]{0,9})\) \}\n?")


def source_increment(source):
    """The source witness includes the checked (nonfolded) addition."""
    match = INCREMENT_SOURCE.fullmatch(source)
    if not match:
        raise ValueError("unsupported increment call source")
    n = int(match[1])
    if not 0 < n + 1 < (1 << 31):
        raise ValueError("increment outside checked int range")
    return n


BINARY_SUM_SOURCE = re.compile(rb"noinline sum_two\(int x, int y\) \{ return x\+y \}\nmain\(\) \{ return sum_two\((0|-?[1-9][0-9]{0,9}),(0|-?[1-9][0-9]{0,9})\) \}\n?")


def source_binary_sum(source):
    match = BINARY_SUM_SOURCE.fullmatch(source)
    if not match:
        raise ValueError("unsupported binary sum call source")
    a, b = int(match[1]), int(match[2])
    if not all(-(1 << 31) <= n < (1 << 31) for n in (a, b, a+b)):
        raise ValueError("binary sum outside checked int range")
    return a, b


BINARY_OPERATION = {
    "binary_difference": ("difference", "-", "sub", lambda a, b: a-b),
    "binary_product": ("product", "*", "mul", lambda a, b: a*b),
}


def source_binary_operation(source, kind):
    name, operator, _, evaluate = BINARY_OPERATION[kind]
    prefix = f"noinline {name}(int x, int y) {{ return x{operator}y }}\nmain() {{ return {name}(".encode()
    pattern = re.escape(prefix) + rb"(0|-?[1-9][0-9]{0,9}),(0|-?[1-9][0-9]{0,9})\) \}\n?"
    match = re.fullmatch(pattern, source)
    if not match:
        raise ValueError(f"unsupported {name} call source")
    a, b = int(match[1]), int(match[2])
    if not all(-(1 << 31) <= n < (1 << 31) for n in (a, b, evaluate(a, b))):
        raise ValueError(f"{name} outside checked int range")
    return a, b


CHOOSE_SOURCE = re.compile(rb"noinline choose\(int x, int y\) \{ return x if x<y else y \}\nmain\(\) \{ return choose\((0|-?[1-9][0-9]{0,9}),(0|-?[1-9][0-9]{0,9})\) \}\n?")


def source_choose(source):
    match = CHOOSE_SOURCE.fullmatch(source)
    if not match:
        raise ValueError("unsupported conditional minimum call source")
    a, b = int(match[1]), int(match[2])
    if not -(1 << 31) <= a < (1 << 31) or not -(1 << 31) <= b < (1 << 31):
        raise ValueError("conditional minimum outside signed int range")
    return a, b


MAXIMUM_SOURCE = re.compile(rb"noinline choose\(int x, int y\) \{ return x if x>y else y \}\nmain\(\) \{ return choose\((0|-?[1-9][0-9]{0,9}),(0|-?[1-9][0-9]{0,9})\) \}\n?")


def source_maximum(source):
    match = MAXIMUM_SOURCE.fullmatch(source)
    if not match:
        raise ValueError("unsupported conditional maximum call source")
    a, b = int(match[1]), int(match[2])
    if not all(-(1 << 31) <= n < (1 << 31) for n in (a, b)):
        raise ValueError("conditional maximum outside signed int range")
    return a, b


def source_arithmetic(source):
    """Find an untrusted witness. Lean independently recognizes exact bytes
    and evaluates the canonical AST, checking every 32-bit operation."""
    if len(source) > 2048:
        raise ValueError("arithmetic source exceeds certificate limit")
    body = source.removesuffix(b"\n")
    if not body.startswith(EXPR_PREFIX) or not body.endswith(EXPR_SUFFIX):
        raise ValueError("unsupported arithmetic main")
    data = body[len(EXPR_PREFIX):-len(EXPR_SUFFIX)]

    def checked(n):
        if not -(1 << 31) <= n < (1 << 31):
            raise ValueError("arithmetic operation outside checked int range")
        return n

    def parse(pos, depth):
        if depth > 32 or pos >= len(data):
            raise ValueError("arithmetic nesting or syntax")
        if data[pos:pos + 1] != b"(":
            match = INT_TOKEN.match(data, pos)
            if match is None or len(match[0]) > 11:
                raise ValueError("unsupported integer")
            n = checked(int(match[0]))
            if str(n).encode() != match[0]:
                raise ValueError("noncanonical integer")
            return n, n, match.end()
        left, a, pos = parse(pos + 1, depth + 1)
        op = OPS.get(data[pos:pos + 3])
        if op is None:
            raise ValueError("unsupported arithmetic operator")
        right, b, pos = parse(pos + 3, depth + 1)
        if data[pos:pos + 1] != b")":
            raise ValueError("missing arithmetic parenthesis")
        n = checked(a + b if op == "add" else a - b if op == "sub" else a * b)
        return (op, left, right), n, pos + 1

    expr, value, end = parse(0, 0)
    if end != len(data) or isinstance(expr, int):
        raise ValueError("unsupported or noncanonical arithmetic expression")
    return expr, value


def lean_expression(expr):
    if isinstance(expr, int):
        return f"(ClosedIntExpr.literal ({expr}))"
    op, left, right = expr
    if op not in OPS.values():
        raise ValueError("unsupported arithmetic witness")
    return f"(ClosedIntExpr.{op} {lean_expression(left)} {lean_expression(right)})"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def run(args, **kwargs):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True,
                            timeout=180, **kwargs)
    if result.returncode:
        raise RuntimeError(f"{args[0]} exited {result.returncode}\n"
                           f"{result.stdout[-6000:]}\n{result.stderr[-6000:]}")
    return result.stdout.strip()


def model_environment(model, lean, work):
    if run(["git", "-C", model, "rev-parse", "HEAD"]) != MODEL:
        raise ValueError("Rattle checkout does not match pinned model")
    if run(["git", "-C", model, "status", "--porcelain", "--untracked-files=no", "--", "."]):
        raise ValueError("Rattle model checkout has tracked modifications")
    version = run([lean, "--version"])
    if f"version {VERSION}," not in version or f"commit {LEAN_COMMIT}," not in version:
        raise ValueError(f"expected pinned Lean {VERSION} commit {LEAN_COMMIT} for Rattle")
    # Ask Lake to validate dependency traces without compiling, downloading
    # caches, updating the checkout, or accepting stale model build objects.
    lake = lean.parent / "lake"
    build_env = dict(os.environ, PATH=str(lean.parent) + os.pathsep + os.environ.get("PATH", ""))
    build_env.pop("LEAN_PATH", None)
    for package, target in (("x86/lean", "X86.Proofs.Instances"), ("x86-demo", "X86Demo")):
        run([lake, "--no-build", "--no-cache", "build", target],
            cwd=model / package, env=build_env)
    paths = [model / p / ".lake/build/lib/lean" for p in ("x86/lean", "x86-user/lean", "x86-demo")]
    if any(not p.is_dir() for p in paths):
        raise ValueError("build the pinned x86-model Lean libraries with lake first")
    # Do not inherit arbitrary other model search paths.
    return dict(os.environ, LEAN_PATH=os.pathsep.join(map(str, [work, *paths])))


def fixture(bytes_, literal, accepted, name, source=None, expression=None):
    # Embed the entire file in the term, not compiler-produced assembly or IR.
    if len(bytes_) > 4096:
        raise ValueError("image outside this small validator's scope")
    values = ", ".join(f"{b}#8" for b in bytes_)
    term = f"def {name} : List X86.Byte := [{values}]\n"
    if expression in (("choose",), ("maximum",)):
        if source is None:
            raise ValueError("conditional selection witness requires source bytes")
        mode = " true" if expression == ("maximum",) else ""
        a, b = literal
        source_values = ", ".join(f"{byte}#8" for byte in source)
        predicate = f"checkChoose [{source_values}] {name} ({a}) ({b}){mode}"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : ChooseProgramTheorem [{source_values}] "
                           f"{name} ({a}) ({b}){mode} := checkedChooseProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if expression == ("binary_sum",):
        if source is None:
            raise ValueError("binary sum witness requires source bytes")
        a, b = literal
        source_values = ", ".join(f"{byte}#8" for byte in source)
        predicate = f"checkSignedBinarySum [{source_values}] {name} ({a}) ({b})"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : SignedBinarySumProgramTheorem [{source_values}] "
                           f"{name} ({a}) ({b})  := checkedSignedBinarySumProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if expression in (("binary_difference",), ("binary_product",)):
        if source is None:
            raise ValueError("binary arithmetic witness requires source bytes")
        a, b = literal
        operation = BINARY_OPERATION[expression[0]][2]
        source_values = ", ".join(f"{byte}#8" for byte in source)
        predicate = f"checkSignedArithmetic .{operation} [{source_values}] {name} ({a}) ({b})"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : SignedArithmeticProgramTheorem .{operation} [{source_values}] "
                           f"{name} ({a}) ({b}) := checkedSignedArithmeticProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if expression == ("increment",):
        if source is None:
            raise ValueError("increment witness requires source bytes")
        source_values = ", ".join(f"{b}#8" for b in source)
        predicate = f"checkIncrement [{source_values}] {name} ({literal})"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : IncrementProgramTheorem [{source_values}] "
                           f"{name} ({literal}) := checkedIncrementProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if expression == ("identity",):
        if source is None:
            raise ValueError("identity witness requires source bytes")
        source_values = ", ".join(f"{b}#8" for b in source)
        predicate = f"checkIdentity [{source_values}] {name} ({literal})"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : IdentityProgramTheorem [{source_values}] "
                           f"{name} ({literal}) := checkedIdentityProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if expression is not None:
        if source is None:
            raise ValueError("arithmetic witness requires source bytes")
        source_values = ", ".join(f"{b}#8" for b in source)
        expr = lean_expression(expression)
        predicate = f"checkArithmetic [{source_values}] {name} {expr} ({literal})"
        if accepted:
            return term + (f"theorem {name}_checked : {predicate} = true := by decide +kernel\n"
                           f"theorem {name}_execution : ArithmeticProgramTheorem [{source_values}] "
                           f"{name} {expr} ({literal}) := checkedArithmeticProgram {name}_checked\n"
                           f"#print axioms {name}_execution\n")
        return term + f"example : {predicate} = false := by decide +kernel\n"
    if source is not None:
        source_values = ", ".join(f"{b}#8" for b in source)
        if accepted:
            term += (f"theorem {name}_checked : checkSource [{source_values}] "
                     f"{name} ({literal}) = true := by decide +kernel\n"
                     f"theorem {name}_execution : LiteralProgramTheorem [{source_values}] "
                     f"{name} ({literal}) := checkedLiteralProgram {name}_checked\n"
                     f"#print axioms {name}_execution\n")
            return term
        term += f"example : checkSource [{source_values}] {name} ({literal}) = "
    else:
        term += f"example : check {name} {literal % 256}#8 = "
    return term + f"{str(accepted).lower()} := by decide +kernel\n"


def changed(data, offset, value):
    result = bytearray(data)
    result[offset] = value
    return bytes(result)


def cases(compiler, work):
    env = dict(os.environ, XDG_CACHE_HOME=str(work / "cache"),
               XDG_STATE_HOME=str(work / "state"))
    result = []
    # Exhaust the different target tags; exercise the sign-extension boundary.
    for target in TARGETS:
        for n in (0, 1, 42, 127, 128, 255, -1, 256):
            source = f"main() {{ return {n} }}\n".encode()
            name = f"exit_{target[-2:]}_{str(n).replace('-', 'neg')}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_literal(source), True, name, source))
            if target == "x86-64-v3" and n == 42:
                # Corrupt checked structure or an executed instruction. No
                # mutated image is ever executed, even by the model runner.
                for label, offset, byte in (
                    ("magic", 0, 0), ("machine", 18, 0), ("entry", 24, 177),
                    ("phoff", 32, 65), ("phnum", 56, 1), ("ph_type", 64, 2),
                    ("permissions", 68, 7), ("filesize", 96, 0),
                    ("stack_exec", 124, 7), ("opcode", 176, 0x90),
                    ("immediate", 177, 43), ("pop", 178, 0x58),
                    ("syscall_number", 180, 61), ("syscall", 182, 0x90),
                ):
                    result.append((changed(data, offset, byte), 42, False, "reject_" + label, None))
                result.append((data, 43, False, "reject_wrong_expected", None))
                result.append((data[:182], 42, False, "reject_truncated", None))
                result.append((data, 42, False, "reject_source_changed", b"main() { return 43 }\n"))
                result.append((data, 42, False, "reject_source_extra", source + b"print(42)\n"))
    arithmetic = (
        "(2 + (3 * 4))", "((7 - 9) * 64)", "((2147483647 - 2147483646) - 1)",
        "((1 - 2) * -1)", "((127 + 1) * 2)", "(-2147483648 + 1)",
    )
    for target in TARGETS:
        for j, expression in enumerate(arithmetic):
            source = f"main() {{ return {expression} }}\n".encode()
            expr, n = source_arithmetic(source)
            name = f"arithmetic_{target[-2:]}_{j}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, n, True, name, source, expr))
            if target == "x86-64-v3" and j == 0:
                result.extend([
                    (data, n + 256, False, "reject_arithmetic_exact_value", source, expr),
                    (data, n, False, "reject_arithmetic_extra", source + b"print(1)\n", expr),
                    (data, n, False, "reject_arithmetic_source", b"main() { return (2 + (3 * 5)) }\n", expr),
                    (changed(data, 177, 15), n, False, "reject_arithmetic_image", source, expr),
                    (data, 14, False, "reject_arithmetic_overflow",
                     b"main() { return ((2147483647 + 1) - 2147483634) }\n",
                     ("sub", ("add", 2147483647, 1), 2147483634)),
                ])
    for target in TARGETS:
        for n in (1, 42, 128, 255, 256, 2147483647):
            source = f"noinline id(int x) {{ return x }}\nmain() {{ return id({n}) }}\n".encode()
            name = f"identity_{target[-2:]}_{n}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_identity(source), True, name, source, ("identity",)))
            if target == "x86-64-v3" and n == 42:
                # Exercise independently decoded control-transfer targets, saved
                # stack data, register values, and the source/image binding.
                for label, offset, value in (
                    ("entry", 24, 176), ("call_main", 200, 0),
                    ("call_identity", 183, 4), ("save", 176, 0x50),
                    ("restore", 187, 0x58), ("return_main", 188, 0x90),
                    ("return_identity", 198, 0x90), ("arg", 178, 43),
                    ("result", 197, 0xc1), ("exit", 210, 0x90),
                ):
                    result.append((changed(data, offset, value), n, False,
                                   "reject_identity_" + label, source, ("identity",)))
                result.extend([
                    (data, 43, False, "reject_identity_wrong_result", source, ("identity",)),
                    (data, n, False, "reject_identity_extra", source + b"print(1)\n", ("identity",)),
                    (data, n, False, "reject_identity_other_source", source.replace(b"return x", b"return 7"), ("identity",)),
                    (data[:198], n, False, "reject_identity_truncated", source, ("identity",)),
                ])
    for target in TARGETS:
        for n in (1, 41, 127, 255, 2147483646):
            source = f"noinline inc(int x) {{ return x+1 }}\nmain() {{ return inc({n}) }}\n".encode()
            name = f"increment_{target[-2:]}_{n}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_increment(source), True, name, source, ("increment",)))
            if target == "x86-64-v3" and n == 41:
                for label, at, value in (
                    ("add", 199, 0xef), ("immediate", 200, 2),
                    ("sign_extend", 202, 0x89), ("return", 204, 0x90),
                    ("outer_call", 206, 0), ("entry", 24, 199),
                ):
                    result.append((changed(data, at, value), n, False,
                                   "reject_increment_" + label, source, ("increment",)))
                result.extend([
                    (data, n, False, "reject_increment_source", source.replace(b"x+1", b"x+2"), ("increment",)),
                    (data, n, False, "reject_increment_extra", source+b"print(1)\n", ("increment",)),
                    (data, n+1, False, "reject_increment_wrong_value", source, ("increment",)),
                    (data, 2147483647, False, "reject_increment_overflow",
                     source.replace(b"inc(41)", b"inc(2147483647)"), ("increment",)),
                    (data[:204], n, False, "reject_increment_truncated", source, ("increment",)),
                ])
    for target in TARGETS:
        for a, b in ((1, 1), (40, 2), (127, 129), (255, 256), (2147483646, 1),
                     (-1, 2), (2, -1), (-2, -1), (-2147483648, 2147483647),
                     (2147483647, -2147483648), (-2147483648, 0), (0, 2147483647),
                     (0, 1), (1, 0), (0, 0), (-1, 0), (0, -1), (-2147483647, -1)):
            source = f"noinline sum_two(int x, int y) {{ return x+y }}\nmain() {{ return sum_two({a},{b}) }}\n".encode()
            name = f"binary_sum_{target[-2:]}_{str(a).replace('-','neg')}_{str(b).replace('-','neg')}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_binary_sum(source), True, name, source, ("binary_sum",)))
            if target == "x86-64-v3" and (a, b) == (40, 2):
                for label, offset, value in (
                    ("first_arg", 178, 41), ("second_arg", 183, 3),
                    ("call_body", 188, 15), ("add", 218, 0x29), ("source_register", 219, 0xc7),
                    ("sign_extend", 221, 0x89), ("return", 223, 0x90), ("call_main", 225, 0),
                ):
                    result.append((changed(data, offset, value), (a, b), False,
                                   "reject_binary_sum_" + label, source, ("binary_sum",)))
                result.extend([
                    (data, (a, b), False, "reject_binary_sum_source", source.replace(b"x+y", b"x-y"), ("binary_sum",)),
                    (data, (a, b), False, "reject_binary_sum_extra", source + b"print(1)\n", ("binary_sum",)),
                    (data, (a, b + 1), False, "reject_binary_sum_wrong_arg", source, ("binary_sum",)),
                    (data, (2147483647, 1), False, "reject_binary_sum_overflow",
                     source.replace(b"sum_two(40,2)", b"sum_two(2147483647,1)"), ("binary_sum",)),
                    (data[:223], (a, b), False, "reject_binary_sum_truncated", source, ("binary_sum",)),
                ])
            if target == "x86-64-v3" and (a, b) == (-1, 2):
                result.extend([
                    (changed(data, 180, 0xfe), (a,b), False, "reject_signed_sum_negative_argument", source, ("binary_sum",)),
                    (changed(data, 218, 0x29), (a,b), False, "reject_signed_sum_substitution", source, ("binary_sum",)),
                    (data, (-2147483648,-1), False, "reject_signed_sum_underflow",
                     source.replace(b"sum_two(-1,2)", b"sum_two(-2147483648,-1)"), ("binary_sum",)),
                    (data, (-2147483649,2), False, "reject_signed_sum_operand_range",
                     source.replace(b"sum_two(-1,2)", b"sum_two(-2147483649,2)"), ("binary_sum",)),
                ])
            if target == "x86-64-v3" and (a,b) == (0,0):
                result.append((changed(data, 178, 0xf6), (a,b), False,
                               "reject_signed_sum_zero_register", source, ("binary_sum",)))
    for kind, samples in (
        ("binary_difference", ((40, 2), (-1, 2), (2, -1), (-2, -1),
                               (-2147483648, 0), (2147483647, 0), (0, 2147483647),
                               (-1, 2147483647), (0, 0))),
        ("binary_product", ((6, 7), (-6, 7), (6, -7), (-6, -7), (0, 7), (7, 0),
                            (46340, 46340), (-2147483648, 1), (2147483647, 1))),
    ):
        function, operator, operation, _ = BINARY_OPERATION[kind]
        for target in TARGETS:
            for a, b in samples:
                source = f"noinline {function}(int x, int y) {{ return x{operator}y }}\nmain() {{ return {function}({a},{b}) }}\n".encode()
                name = f"{kind}_{target[-2:]}_{str(a).replace('-','neg')}_{str(b).replace('-','neg')}"
                q = work / f"{name}.q"
                q.write_bytes(source)
                image = work / name
                run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
                data = image.read_bytes()
                result.append((data, source_binary_operation(source, kind), True, name, source, (kind,)))
                if target == "x86-64-v3" and (a, b) == samples[0]:
                    entry = int.from_bytes(data[24:32], "little")
                    body = entry - (17 if operation == "mul" else 16)
                    opcode = body + (11 if operation == "mul" else 10)
                    overflow = (46341,46341) if operation == "mul" else (2147483647,-1)
                    bad_source = source.replace(f"{function}({a},{b})".encode(), f"{function}({overflow[0]},{overflow[1]})".encode())
                    result.extend([
                        (changed(data, opcode, 0x31), (a,b), False, f"reject_{kind}_opcode", source, (kind,)),
                        (data, (a,b), False, f"reject_{kind}_source", source.replace(f"x{operator}y".encode(), b"x+y"), (kind,)),
                        (data, (a+1,b), False, f"reject_{kind}_argument", source, (kind,)),
                        (data, overflow, False, f"reject_{kind}_overflow", bad_source, (kind,)),
                        (data[:entry], (a,b), False, f"reject_{kind}_truncated", source, (kind,)),
                    ])
    for target in TARGETS:
        for a, b in ((1, 2), (2, 1), (42, 42), (2147483647, 1), (1, 2147483647),
                     (-1, 2), (2, -1), (-2, -1), (-1, -2), (-2147483648, 2147483647),
                     (2147483647, -2147483648), (-2147483648, -2147483648),
                     (0, 1), (1, 0), (0, 0), (0, -1), (-1, 0)):
            source = f"noinline choose(int x, int y) {{ return x if x<y else y }}\nmain() {{ return choose({a},{b}) }}\n".encode()
            name = f"choose_{target[-2:]}_{str(a).replace('-', 'neg')}_{str(b).replace('-', 'neg')}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_choose(source), True, name, source, ("choose",)))
            if target == "x86-64-v3" and (a, b) == (-2147483648, 2147483647):
                result.extend([
                    (changed(data, 179, 0xc6), (a,b), False, "reject_signed_choose_argument_register", source, ("choose",)),
                    (changed(data, 183, 0x7f), (a,b), False, "reject_signed_choose_argument_sign", source, ("choose",)),
                    (changed(data, 190, 0), (a,b), False, "reject_signed_choose_relative_call", source, ("choose",)),
                    (data, (-2147483649,b), False, "reject_signed_choose_out_of_range",
                     source.replace(b"-2147483648", b"-2147483649"), ("choose",)),
                ])
            if target == "x86-64-v3" and (a, b) == (0, 1):
                result.extend([
                    (changed(data, 178, 0xf6), (a,b), False, "reject_zero_choose_register", source, ("choose",)),
                    (changed(data, 201, 0x7c), (a,b), False, "reject_zero_choose_branch", source, ("choose",)),
                    (data, (a,b), False, "reject_zero_choose_noncanonical_source",
                     source.replace(b"choose(0,1)", b"choose(-0,1)"), ("choose",)),
                ])
            if target == "x86-64-v3" and (a, b) == (2, 1):
                for label, offset, value in (
                    ("first_arg", 178, 3), ("second_arg", 183, 2),
                    ("comparison", 215, 0x31), ("comparison_register", 216, 0xc9),
                    ("conditional_jump", 217, 0x7c), ("conditional_target", 218, 4),
                    ("unreached_move", 221, 0xc3), ("join_jump", 223, 2),
                    ("reached_move", 226, 0xcb), ("return", 230, 0x90),
                    ("call_main", 232, 0),
                ):
                    result.append((changed(data, offset, value), (a, b), False,
                                   "reject_choose_" + label, source, ("choose",)))
                result.extend([
                    (data, (a,b), False, "reject_choose_source", source.replace(b"x<y", b"x>y"), ("choose",)),
                    (data, (a,b), False, "reject_choose_extra", source+b"print(1)\n", ("choose",)),
                    (data, (a,b+1), False, "reject_choose_wrong_arg", source, ("choose",)),
                    (data[:230], (a,b), False, "reject_choose_truncated", source, ("choose",)),
                    (data, (2147483648,1), False, "reject_choose_out_of_range",
                     source.replace(b"choose(2,1)", b"choose(2147483648,1)"), ("choose",)),
                ])
    for target in TARGETS:
        for a, b in ((2, 1), (1, 2), (1, 1), (0, 0), (0, -1), (-1, 0), (-1, -2),
                     (-2147483648, 2147483647), (2147483647, -2147483648)):
            source = f"noinline choose(int x, int y) {{ return x if x>y else y }}\nmain() {{ return choose({a},{b}) }}\n".encode()
            name = f"maximum_{target[-2:]}_{str(a).replace('-', 'neg')}_{str(b).replace('-', 'neg')}"
            q = work / f"{name}.q"
            q.write_bytes(source)
            image = work / name
            run([compiler, "build", q, "-o", image, f"--target={target}"], env=env, cwd=work)
            data = image.read_bytes()
            result.append((data, source_maximum(source), True, name, source, ("maximum",)))
            if target == "x86-64-v3" and (a, b) == (2, 1):
                entry = int.from_bytes(data[24:32], "little")
                branch = entry - 23 + 9
                result.extend([
                    (changed(data, branch, 0x7d), (a,b), False, "reject_maximum_minimum_opcode", source, ("maximum",)),
                    (changed(data, branch + 1, 4), (a,b), False, "reject_maximum_wrong_target", source, ("maximum",)),
                    (data, (a,b), False, "reject_maximum_minimum_source", source.replace(b"x>y",b"x<y"), ("maximum",)),
                    (data, (a,b+1), False, "reject_maximum_wrong_arg", source, ("maximum",)),
                    (data, (a,b), False, "reject_maximum_extra", source+b"print(1)\n", ("maximum",)),
                    (data[:entry], (a,b), False, "reject_maximum_truncated", source, ("maximum",)),
                ])
    return result


def proof_batches(trials, size):
    if not 1 <= size <= 16:
        raise ValueError("proof batch size must be between 1 and 16")
    return [trials[i:i + size] for i in range(0, len(trials), size)]


def profile_header(profile):
    if profile not in TARGETS:
        raise ValueError("unsupported certificate profile")
    hashes = [digest((ROOT / "tests/verification" / (name + ".lean")).read_bytes())
              for name in PROOF_MODULES]
    hashes.append(digest(Path(__file__).read_bytes()))
    checker = digest("".join(hashes).encode("ascii"))
    return (f"-- Requested profile: {profile}\n"
            f"-- Rattle: {MODEL}; Lean: {LEAN_COMMIT}; checker: {checker}\n"
            "-- Conditional common-instruction program theorem; not full profile certification.\n")


def prove_batch(trials, lean, work, env, certificate=None, profile=None, replay=None):
    if not trials or ((certificate is not None or replay is not None or profile is not None) and len(trials) != 1):
        raise ValueError("a certificate requires exactly one image")
    if (certificate is not None or replay is not None) and profile is None:
        raise ValueError("a certificate requires an explicit requested profile")
    if certificate is not None and replay is not None:
        raise ValueError("choose certificate creation or replay")
    names, expected, terms, reports = set(), [], [], []
    for data, literal, accepted, name, source, *expression in trials:
        if name in names:
            raise ValueError(f"duplicate proof name {name}")
        names.add(name)
        terms.append(fixture(data, literal, accepted, name, source, *expression))
        if accepted and source is not None:
            expected.append(f"'{name}_execution' depends on axioms: [propext, Classical.choice, Quot.sound]")
        reports.append(f"PASS {name}: {'valid' if accepted else 'rejected'} sha256={digest(data)}")
    path = work / f"{trials[0][3]}.lean"
    contents = ((profile_header(profile) if profile is not None else "") +
                "import RattleArithmetic\nimport RattleIdentity\nimport RattleIncrement\nimport RattleBinarySum\nimport RattleChoose\nimport RattleSignedSum\nopen Quicksand.FinalImage\n"
                "set_option maxRecDepth 4096\nset_option maxHeartbeats 4000000\n" + "".join(terms)).encode("utf-8")
    if replay is not None and replay.read_bytes() != contents:
        raise ValueError("stale or mismatched certificate: exact source, image, profile and checker must match")
    path.write_bytes(contents)
    report = run([lean, "-DwarningAsError=true", path], cwd=work, env=env)
    if report.splitlines() != expected:
        raise RuntimeError(f"unexpected theorem assumptions for {path.name}: {report}")
    if certificate is not None:
        with certificate.open("xb") as output:
            output.write(path.read_bytes())
    return reports


def check_profile_replay(trials, lean, work, env):
    for case, label in (("identity_v1_42", "identity"), ("choose_v1_2_1", "choose"), ("maximum_v1_2_1", "maximum"),
                        ("binary_difference_v1_40_2", "difference"), ("binary_product_v1_6_7", "product")):
        first = next(t for t in trials if t[3] == case)
        image, value, accepted, _, source, *expression = first
        pair = [(image, value, accepted, f"profile_{label}", source, *expression)]
        old = work / f"profile-{label}-v1-certificate.lean"
        fresh = work / f"profile-{label}-v2-certificate.lean"
        prove_batch(pair, lean, work, env, old, "x86-64-v1")
        prove_batch(pair, lean, work, env, profile="x86-64-v1", replay=old)
        try:
            prove_batch(pair, lean, work, env, profile="x86-64-v2", replay=old)
        except ValueError as error:
            if "stale or mismatched certificate" not in str(error):
                raise
        else:
            raise AssertionError("profile-only change accepted stale certificate")
        prove_batch(pair, lean, work, env, fresh, "x86-64-v2")
        prove_batch(pair, lean, work, env, profile="x86-64-v2", replay=fresh)
        print(f"PASS {label} profile replay: same source/image {digest(image)}, stale v1 rejected under v2, fresh v2 kernel-checked", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, required=True, help="pinned Rattle x86-model directory")
    parser.add_argument("--lean", type=Path, required=True, help="Lean 4.33.1 executable")
    parser.add_argument("--compiler", type=Path, default=ROOT / "qs")
    parser.add_argument("--jobs", type=int, default=2, help="parallel independent proof files")
    parser.add_argument("--batch-size", type=int, default=8, help="kernel-checked fixtures per proof file (1-16)")
    parser.add_argument("--source", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--profile", choices=TARGETS, help="required requested x86-64 profile for a supplied pair")
    parser.add_argument("--certificate", type=Path, help="save exact profile-bound checked Lean source for a supplied pair")
    parser.add_argument("--replay-certificate", type=Path, help="reject stale evidence, then independently kernel-check a matching supplied pair")
    args = parser.parse_args()
    if args.jobs < 1 or args.jobs > 16:
        parser.error("--jobs must be between 1 and 16")
    if not 1 <= args.batch_size <= 16:
        parser.error("--batch-size must be between 1 and 16")
    if bool(args.source) != bool(args.binary):
        parser.error("--source and --binary must be supplied together")
    if bool(args.profile) != bool(args.source):
        parser.error("--profile is required with a supplied source and binary, and only with a supplied pair")
    if (args.certificate or args.replay_certificate) and not args.source:
        parser.error("certificate creation or replay requires --source, --binary and --profile")
    if args.certificate and args.replay_certificate:
        parser.error("choose certificate creation or replay")
    model, lean = args.model.resolve(), args.lean.resolve()
    with tempfile.TemporaryDirectory(prefix="qs-rattle-final-") as directory:
        work = Path(directory)
        env = model_environment(model, lean, work)
        for name in PROOF_MODULES:
            module = work / f"{name}.lean"
            module.write_bytes((ROOT / "tests/verification" / module.name).read_bytes())
            run([lean, "-DwarningAsError=true", "-o", work / f"{name}.olean",
                 module], cwd=work, env=env)
        if args.source:
            source = args.source.read_bytes()
            image = args.binary.read_bytes()
            parsers = ((source_literal, None), (source_identity, ("identity",)), (source_increment, ("increment",)),
                       (source_binary_sum, ("binary_sum",)),
                       (lambda text: source_binary_operation(text, "binary_difference"), ("binary_difference",)),
                       (lambda text: source_binary_operation(text, "binary_product"), ("binary_product",)),
                       (source_choose, ("choose",)), (source_maximum, ("maximum",)))
            for parse, expression in parsers:
                try:
                    literal = parse(source)
                except ValueError:
                    continue
                trials = [(image, literal, True, "supplied_image", source, expression)]
                break
            else:
                expression, literal = source_arithmetic(source)
                trials = [(image, literal, True, "supplied_image", source, expression)]
            print(f"source SHA256 {digest(source)}; image SHA256 {digest(image)}; requested profile {args.profile}", flush=True)
        else:
            trials = cases(args.compiler.resolve(), work)
        batches = proof_batches(trials, args.batch_size)
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for reports in pool.map(lambda batch: prove_batch(batch, lean, work, env, args.certificate,
                                                               args.profile, args.replay_certificate), batches):
                for report in reports:
                    print(report, flush=True)
        if not args.source:
            check_profile_replay(trials, lean, work, env)
        print(f"{len(trials)} exact-byte model checks; literal, closed checked arithmetic, and canonical noinline identity/increment/signed add/subtract/multiply/conditional minimum/maximum calls have conditional model theorems; C16 remains open")


if __name__ == "__main__":
    main()
