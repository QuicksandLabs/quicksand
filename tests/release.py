import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
MARKER = ".quicksand-release-snapshot"
CLANG_TESTS = ("test_compiler", "test_lambdas", "test_native_integer",
               "test_stored_generators", "test_static_text", "test_verification", "test_release_runner", "test_runtime_sections")


def worker_counts(lanes, capacity, fuzz_mode="fork"):
    counts = {name: 1 for name in lanes}
    weights = {"fuzz": 4 if fuzz_mode == "fork" else 7, "sanitize": 5, "gcc-test": 2, "proof": 3}
    heavy = [name for name in weights if name in counts]
    if heavy:
        for _ in range(max(0, capacity - len(lanes))):
            lane = max(heavy, key=lambda name: weights[name] / counts[name])
            counts[lane] += 1
    return counts


def snapshot(archive, target):
    if target.is_symlink():
        raise ValueError(f"refusing to replace symlink {target}")
    if target.exists():
        marker = target / MARKER
        if not marker.is_file() or marker.is_symlink():
            raise ValueError(f"refusing to replace non-release directory {target}")
        shutil.rmtree(target)
    target.mkdir()
    (target / MARKER).write_text("quicksand release snapshot\n", encoding="utf-8")
    with tarfile.open(archive) as source:
        members = source.getmembers()
        for member in members:
            path = Path(member.name)
            if path.is_absolute() or ".." in path.parts or MARKER in path.parts or not (member.isfile() or member.isdir()):
                raise ValueError(f"unexpected release archive entry {member.name!r}")
        for member in members:
            path = target / member.name
            if member.isdir():
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            stream = source.extractfile(member)
            if stream is None:
                raise ValueError(f"missing archived file {member.name!r}")
            with stream, path.open("xb") as output:
                shutil.copyfileobj(stream, output)
            path.chmod(member.mode & 0o777)
            os.utime(path, (member.mtime, member.mtime))


def file_sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def build_snapshot_digest(lane):
    # A receipt describes exact source and generated artifact bytes, not
    # timestamp-based make freshness. Unexpected or changed files invalidate
    # the receipt. The caller still reruns all test and proof stages.
    marker = lane / MARKER
    if lane.is_symlink() or not marker.is_file() or marker.is_symlink():
        raise ValueError("not an owned release snapshot")
    manifest = []
    for path in sorted(lane.rglob("*")):
        mode = path.lstat().st_mode
        if stat.S_ISDIR(mode):
            continue
        if not stat.S_ISREG(mode):
            raise ValueError("unexpected nonregular release artifact")
        manifest.append((path.relative_to(lane).as_posix(), mode & 0o777, file_sha256(path)))
    return hashlib.sha256(json.dumps(manifest, separators=(",", ":")).encode()).hexdigest()


def build_receipt_identity(ref, archive, gcc_cc, clang_cc, make, fuzz_mode, env):
    # Record only build-relevant environment and tool content; no unrelated
    # account variables enter the receipt. This is exact *local artifact*
    # reuse, not evidence of an independent rebuild under changed headers.
    names = ("PATH", "LD_LIBRARY_PATH", "CC", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH",
             "C_INCLUDE_PATH", "LIBRARY_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX",
             "AS", "LD", "AR", "NM", "OBJCOPY", "RANLIB", "SOURCE_DATE_EPOCH", "LANG", "LC_ALL")
    commands = [*make[:1], *shlex.split(gcc_cc.removeprefix("CC=")), *shlex.split(clang_cc.removeprefix("CC=")),
                "as", "ld", "ar", "nm", "objcopy", "ranlib"]
    tools = {}
    for command in commands:
        if command.startswith("-"):
            continue
        resolved = shutil.which(command, path=env.get("PATH"))
        if resolved:
            path = Path(resolved).resolve()
            tools[str(path)] = file_sha256(path)
    identity = {"version": 1, "ref": ref, "archive": file_sha256(archive), "commands": [gcc_cc, clang_cc, make],
                "fuzz_mode": fuzz_mode, "host": tuple(os.uname()), "tools": tools,
                "environment": {name: env.get(name) for name in names}}
    return hashlib.sha256(json.dumps(identity, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def reusable_build_receipt(path, identity, lanes):
    try:
        if path.is_symlink() or not path.is_file():
            return None
        receipt = json.loads(path.read_text(encoding="utf-8"))
        if receipt.get("identity") != identity:
            return None
        actual = {lane.name: build_snapshot_digest(lane) for lane in lanes}
        return actual if receipt.get("snapshots") == actual else None
    except (OSError, ValueError, AttributeError):
        return None


def record_build_receipt(path, identity, lanes):
    receipt = {"identity": identity, "snapshots": {lane.name: build_snapshot_digest(lane) for lane in lanes}}
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        json.dump(receipt, stream, sort_keys=True)
    try:
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def run_stage(stage, logs, base_env):
    name, cwd, command, *overrides = stage
    log_path = logs / (name + ".log")
    state = logs / (name + "-state")
    state.mkdir()
    env = dict(base_env, XDG_CACHE_HOME=str(state / "cache"), XDG_STATE_HOME=str(state / "state"))
    if overrides:
        env.update(overrides[0])
    if name == "clang-test":
        env["PYTHONPATH"] = str(cwd / "tests")
    start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="qs-release-", dir="/tmp") as scratch:
        env["TMPDIR"] = scratch
        with log_path.open("w", encoding="utf-8") as log:
            log.write(shlex.join(command) + "\n")
            log.flush()
            result = subprocess.run(command, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT)
    return name, result.returncode, time.monotonic() - start, log_path


def run_phases(stages, jobs, logs, env):
    with ThreadPoolExecutor(max_workers=min(jobs, len(stages))) as pool:
        work = [pool.submit(run_stage, stage, logs, env) for stage in stages]
        ok = True
        for future in as_completed(work):
            name, status, elapsed, log = future.result()
            print(f"{name:14} {elapsed:7.2f} s {'PASS' if status == 0 else 'FAIL'}  {log}", flush=True)
            ok &= status == 0
    return ok


def mutation_windows(count, jobs):
    width = max(256, (count + jobs * 4 - 1) // (jobs * 4))
    return [(start, min(width, count - start)) for start in range(0, count, width)]


def discover_shards(cwd, jobs, env):
    inventory = json.loads(subprocess.check_output(
        [sys.executable, "-B", "tests/run_tests.py", "--plan", str(jobs * 3)],
        cwd=cwd, env=env, text=True))
    plan = inventory["shards"]
    modules, ids = [], []
    for shard in plan:
        modules.extend(map(int, shard["selection"].split(",")))
        ids.extend(shard["ids"])
    if not ids or sorted(modules) != list(range(inventory["modules"])) or sorted(ids) != sorted(inventory["ids"]):
        raise ValueError("invalid test shard manifest")
    return plan


def discover_direct_tests(cwd, make, target, env):
    names = subprocess.check_output(
        [*make, "-s", "print-" + target], cwd=cwd, env=env, text=True).splitlines()
    if not names or len(names) != len(set(names)):
        raise ValueError("invalid direct C test manifest")
    for name in names:
        if not name or not name.isascii() or not all(c.isalnum() or c == "-" for c in name):
            raise ValueError("invalid direct C test program")
        binary = cwd / "build" / name
        if not binary.is_file() or not os.access(binary, os.X_OK):
            raise ValueError("missing direct C test executable: " + name)
    return names


def direct_test_stages(lane, cwd, names, overrides, weight):
    heavy = ("runtime-", "team-", "x86-", "risc-", "quartz-")
    return [(weight * (80 if name.startswith(heavy) else 15),
             (f"{lane}-c-{name}", cwd, [f"./build/{name}"], overrides)) for name in names]


def collect_direct_logs(logs, lane, names):
    with (logs / (lane + "-c.log")).open("w", encoding="utf-8") as aggregate:
        for name in names:
            log = logs / f"{lane}-c-{name}.log"
            if not log.is_file():
                raise ValueError(f"missing direct C test report: {name}")
            aggregate.write(f"=== {name} ===\n")
            aggregate.write(log.read_text(encoding="utf-8"))
            aggregate.write("\n")
    return len(names)


def collect_shards(logs, lane, plan):
    ran = skipped = 0
    with (logs / (lane + ".log")).open("w", encoding="utf-8") as aggregate:
        aggregate.write((logs / (lane + "-c.log")).read_text(encoding="utf-8"))
        for n, shard in enumerate(plan):
            name = f"{lane}-python-{n}"
            aggregate.write((logs / (name + ".log")).read_text(encoding="utf-8"))
            actual, attempts, skips = json.loads((logs / (name + ".json")).read_text(encoding="utf-8"))
            if actual != shard["ids"] or attempts != len(actual) or skips < 0:
                raise ValueError(f"{name} did not report its exact test manifest")
            ran += attempts
            skipped += skips
        aggregate.write(f"Ran {ran} tests\nOK (skipped={skipped})\n")
    return ran, skipped


def collect_fuzz_windows(logs, windows, depth):
    combined = bytearray()
    for start, count in windows:
        path = logs / f"fuzz-{start}-status.bin"
        outcomes = path.read_bytes()
        if len(outcomes) != count or any(status not in (0, 1) for status in outcomes):
            raise ValueError(f"invalid fuzz window {start}")
        combined.extend(outcomes)
    tail = (logs / "fuzz-depth-status.bin").read_bytes()
    if len(tail) != depth or any(status not in (0, 1) for status in tail):
        raise ValueError("invalid depth fixture report")
    combined.extend(tail)
    (logs / "fuzz-status.bin").write_bytes(combined)
    with (logs / "fuzz.log").open("w", encoding="utf-8") as aggregate:
        for start, _ in windows:
            aggregate.write((logs / f"fuzz-{start}.log").read_text(encoding="utf-8"))
        aggregate.write((logs / "fuzz-depth.log").read_text(encoding="utf-8"))
        aggregate.write(f"{len(combined)} mutation and depth cases, {sum(combined)} safely rejected\n")
    return len(combined)


def balanced_phases(stages, proof, jobs, logs, env):
    tested = run_phases(stages, jobs, logs, env)
    proved = run_phases([proof], 1, logs, env) if proof else True
    return tested and proved


def balanced_checks(args, gcc, gcc_cc, make, logs, env, proof=None):
    count = 256 if args.smoke else 50000
    windows = mutation_windows(count, args.jobs)
    plan = json.loads(subprocess.check_output(
        [sys.executable, "-B", "tests/fuzz.py", "--plan", "--cases", str(count)],
        cwd=gcc, env=env, text=True))
    if plan["mutations"] != count or plan["depth"] <= 0:
        raise ValueError("invalid fuzz corpus plan")
    weighted = []
    manifests = {}
    direct_manifests = {}
    for lane, target, overrides, weight in (
        ("sanitize", "sanitize-c", {"QS": "build/qs-sanitize", "QS_IMAGE_TEST": "build/artifacts-sanitize",
                                     "QS_DIGEST_TEST": "build/digest-sanitize"}, 5),
        ("gcc-test", "test-c", {"QS_IMAGE_TEST": "build/artifacts"}, 2),
    ):
        manifest = discover_shards(gcc, args.jobs, dict(env, **overrides))
        manifests[lane] = manifest
        direct = discover_direct_tests(gcc, make, target, dict(env, **overrides))
        direct_manifests[lane] = direct
        weighted.extend(direct_test_stages(lane, gcc, direct, overrides, weight))
        for n, shard in enumerate(manifest):
            name = f"{lane}-python-{n}"
            command = [sys.executable, "-B", "tests/run_tests.py", "--worker", shard["selection"],
                       "--report", str(logs / (name + ".json"))]
            weighted.append((weight * len(shard["ids"]), (name, gcc, command, overrides)))
    fuzz = [sys.executable, "-B", "tests/fuzz.py", "--jobs", "1"]
    if args.fuzz_mode == "fork":
        fuzz.extend(["--fork-driver", "build/qs-fuzz-fork"])
    if args.fuzz_cache:
        fuzz.extend(["--cache-dir", str(args.output.resolve() / "fuzz-evidence-v1")])
    fuzz_env = {"QS": "build/qs-sanitize"}
    for start, length in windows:
        name = f"fuzz-{start}"
        command = [*fuzz, "--cases", str(length), "--start", str(start), "--mutations-only",
                   "--results", str(logs / (name + "-status.bin"))]
        weighted.append((length / 4, (name, gcc, command, fuzz_env)))
    weighted.append((1000, ("fuzz-depth", gcc, [*fuzz, "--cases", "0",
                     "--results", str(logs / "fuzz-depth-status.bin")], fuzz_env)))
    stages = [stage for _, stage in sorted(weighted, key=lambda item: -item[0])]
    start = time.monotonic()
    if not balanced_phases(stages, proof, args.jobs, logs, env):
        return False
    for lane, manifest in manifests.items():
        direct = collect_direct_logs(logs, lane, direct_manifests[lane])
        ran, skipped = collect_shards(logs, lane, manifest)
        print(f"{lane}: {ran} tests, {skipped} skipped, exact assigned manifest; {direct} direct C tests", flush=True)
    fuzzed = collect_fuzz_windows(logs, windows, plan["depth"])
    if args.fuzz_cache:
        import re
        evidence = re.findall(r"fuzz evidence [0-9a-f]{64}: ([0-9]+) exact cached, ([0-9]+) fresh cases",
                              (logs / "fuzz.log").read_text(encoding="utf-8"))
        reused, fresh = (sum(int(row[j]) for row in evidence) for j in (0, 1))
        if len(evidence) != len(windows) + 1 or reused + fresh != fuzzed:
            raise ValueError("incomplete fuzz evidence report")
        print(f"fuzz evidence: {reused} exact cached, {fresh} fresh cases", flush=True)
    print(f"fuzz: {fuzzed} cases, exact ordered status vector", flush=True)
    print(f"balanced validation: {time.monotonic() - start:.2f} s", flush=True)
    return True


def make_command():
    version = subprocess.check_output(["make", "--version"], text=True).splitlines()[0].split()
    if version[:2] == ["GNU", "Make"]:
        numbers = version[2].split(".")
        if tuple(map(int, numbers[:2])) >= (4, 4):
            return ["make", "--jobserver-style=pipe"]
    return ["make"]


def compiler_command(command, cache):
    words = shlex.split(command)
    if not words:
        raise ValueError("compiler command must not be empty")
    if cache:
        words.insert(0, cache)
    return "CC=" + shlex.join(words)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ref", default="HEAD")
    parser.add_argument("--jobs", type=int, default=min(8, len(os.sched_getaffinity(0))))
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "release-check")
    parser.add_argument("--gcc", default="gcc")
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--ccache", help="path to an optional local compiler cache")
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--verify-large", action="store_true")
    parser.add_argument("--verify-cache", action="store_true", help="reuse checked ESBMC results in the release output cache")
    parser.add_argument("--verify-claims", action="store_true", help="reuse native ESBMC claims in the release output cache")
    parser.add_argument("--audit-verify-claims", action="store_true", help="re-solve native ESBMC cached claims")
    scheduling = parser.add_mutually_exclusive_group()
    scheduling.add_argument("--balanced", dest="balanced", action="store_true", help="share workers across exact module shards and mutation windows (default)")
    scheduling.add_argument("--legacy-lanes", dest="balanced", action="store_false", help="use fixed per-suite worker allocations for comparison")
    parser.set_defaults(balanced=True)
    parser.add_argument("--build-only", action="store_true", help="prepare cached objects; do not run tests")
    parser.add_argument("--smoke", action="store_true", help="only 256 mutations; not a release pass")
    parser.add_argument("--fuzz-mode", choices=("fork", "exec"), default="fork", help="fresh child per case; exec also repeats process startup")
    parser.add_argument("--fuzz-cache", action="store_true", help="reuse exact same-artifact self-contained evidence on balanced fuzz windows")
    parser.add_argument("--reuse-build", action="store_true", help="reuse a verified unchanged local source and build snapshot; rerun every validation stage")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("jobs must be positive")
    if args.fuzz_cache and not args.balanced:
        parser.error("--fuzz-cache requires the balanced release runner")
    if (args.verify_cache or args.verify_claims) and not (args.verify or args.verify_large):
        parser.error("proof caches require --verify or --verify-large")
    if args.audit_verify_claims and (not args.verify_claims or args.verify_cache):
        parser.error("--audit-verify-claims requires --verify-claims without --verify-cache")
    cache = shutil.which(args.ccache) if args.ccache else None
    if args.ccache and not cache:
        parser.error("compiler cache executable not found")
    work = args.output.resolve()
    work.mkdir(parents=True, exist_ok=True)
    lock_path = work / ".lock"
    with lock_path.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            parser.error("another release check is using this output directory")
        ref = subprocess.check_output(["git", "rev-parse", "--verify", "--end-of-options", args.ref + "^{commit}"],
                                      cwd=ROOT, text=True).strip()
        logs = work / f"run-{ref[:12]}-{time.time_ns()}"
        logs.mkdir()
        archive = logs / "source.tar"
        subprocess.run(["git", "archive", "--format=tar", "-o", archive, ref], cwd=ROOT, check=True)
        gcc, clang = work / "gcc", work / "clang"
        env = {key: value for key, value in os.environ.items()
               if not key.startswith("CCACHE_") and key not in ("QS", "QS_IMAGE_TEST", "QS_DIGEST_TEST", "PYTHONPATH",
                                                                 "MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES")}
        if cache:
            config = work / "ccache.conf"
            config.write_text("compiler_check = content\nhard_link = false\nsloppiness =\n", encoding="utf-8")
            env.update(CCACHE_DIR=str(work / "objects"), CCACHE_CONFIGPATH=str(config))
        clang_jobs = max(1, args.jobs // 4)
        gcc_jobs = max(1, args.jobs - clang_jobs)
        gcc_cc, clang_cc = compiler_command(args.gcc, cache), compiler_command(args.clang, cache)
        make = make_command()
        print(f"{ref} | {args.jobs} workers | {'cached objects' if cache else 'uncached objects'}", flush=True)
        receipt_path = work / "build-evidence-v1.json"
        identity = build_receipt_identity(ref, archive, gcc_cc, clang_cc, make, args.fuzz_mode, env) if args.reuse_build else None
        begin_build = time.monotonic()
        reused = reusable_build_receipt(receipt_path, identity, (gcc, clang)) if identity else None
        if reused is not None:
            for lane, digest in reused.items():
                (logs / (lane + "-build.log")).write_text(f"Reused exact local build snapshot {identity} {digest}\n", encoding="utf-8")
            print(f"build snapshots: exact local evidence reused in {time.monotonic()-begin_build:.2f} s", flush=True)
        else:
            # Default and cache misses still start from the clean archive.
            receipt_path.unlink(missing_ok=True)
            for target in (gcc, clang):
                snapshot(archive, target)
            builds = [
                ("gcc-build", gcc, [*make, f"-j{gcc_jobs}", gcc_cc, "release-build", f"FUZZ_MODE={args.fuzz_mode}"]),
                ("clang-build", clang, [*make, f"-j{clang_jobs}", clang_cc, "qs"]),
            ]
            if not run_phases(builds, args.jobs, logs, env):
                return 1
            if identity:
                record_build_receipt(receipt_path, identity, (gcc, clang))
        archive.unlink()
        if args.build_only:
            print("BUILDS PASSED (tests were not run)", flush=True)
            return 0
        # Short example and Clang lanes end much earlier than the long
        # suites. Finish them first rather than reserving idle worker slots
        # for their entire duration.
        short = [
            ("examples", gcc, [*make, "-j1", gcc_cc, "examples", "EXAMPLE_ARGS=--coverage"]),
            ("principal-results", gcc, [*make, "-j1", gcc_cc, "principal-result-gate"]),
            ("clang-test", clang, [sys.executable, "-B", "-m", "unittest", *CLANG_TESTS]),
        ]
        if not run_phases(short, args.jobs, logs, env):
            return 1
        names = ["fuzz", "sanitize", "gcc-test"]
        if args.verify or args.verify_large:
            names.append("proof")
        split = worker_counts(names, args.jobs, args.fuzz_mode)
        checks = [
            ("fuzz", gcc, [*make, "-j1", gcc_cc, "fuzz", f"FUZZ_JOBS={split['fuzz']}",
                           "FUZZ_CASES=256" if args.smoke else "FUZZ_CASES=50000", f"FUZZ_MODE={args.fuzz_mode}",
                           f"FUZZ_RESULTS={logs / 'fuzz-status.bin'}"]),
            ("sanitize", gcc, [*make, "-j1", gcc_cc, "sanitize", f"TEST_JOBS={split['sanitize']}"]),
            ("gcc-test", gcc, [*make, "-j1", gcc_cc, "test", f"TEST_JOBS={split['gcc-test']}"]),
        ]
        if args.verify or args.verify_large:
            options = ""
            if args.verify_cache:
                options += " --cache-dir " + shlex.quote(str(work / "verification-cache"))
            if args.verify_claims:
                options += " --claim-cache-dir " + shlex.quote(str(work / "verification-claims"))
            if args.audit_verify_claims:
                options += " --audit-claim-cache"
            proof_jobs = args.jobs if args.balanced else split["proof"]
            checks.append(("proof", gcc, [*make, "-j1", gcc_cc, "verify",
                                         f"VERIFY_ARGS=--progress --jobs {proof_jobs}" + options]))
            if args.verify_large:
                checks.append(("proof-large", gcc, [*make, "-j1", gcc_cc, "verify",
                                                    f"VERIFY_ARGS=--progress --jobs {args.jobs}" + options + " --large"]))
        large = checks.pop() if args.verify_large else None
        if args.balanced:
            proof = next((stage for stage in checks if stage[0] == "proof"), None)
            ok = balanced_checks(args, gcc, gcc_cc, make, logs, env, proof)
        else:
            ok = run_phases(checks, args.jobs, logs, env)
        if large:
            ok = ok and run_phases([large], args.jobs, logs, env)
        if not ok:
            return 1
        print("SMOKE PASSED (not a release gate)" if args.smoke else f"RELEASE CHECKS PASSED: {ref}", flush=True)
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
