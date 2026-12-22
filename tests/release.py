import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import fcntl
import os
from pathlib import Path
import shlex
import shutil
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


def run_stage(stage, logs, base_env):
    name, cwd, command = stage
    log_path = logs / (name + ".log")
    state = logs / (name + "-state")
    state.mkdir()
    env = dict(base_env, XDG_CACHE_HOME=str(state / "cache"), XDG_STATE_HOME=str(state / "state"))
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
    parser.add_argument("--build-only", action="store_true", help="prepare cached objects; do not run tests")
    parser.add_argument("--smoke", action="store_true", help="only 256 mutations; not a release pass")
    parser.add_argument("--fuzz-mode", choices=("fork", "exec"), default="fork", help="fresh child per case; exec also repeats process startup")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("jobs must be positive")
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
        for target in (gcc, clang):
            snapshot(archive, target)
        archive.unlink()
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
        builds = [
            ("gcc-build", gcc, [*make, f"-j{gcc_jobs}", gcc_cc, "release-build", f"FUZZ_MODE={args.fuzz_mode}"]),
            ("clang-build", clang, [*make, f"-j{clang_jobs}", clang_cc, "qs"]),
        ]
        if not run_phases(builds, args.jobs, logs, env):
            return 1
        if args.build_only:
            print("BUILDS PASSED (tests were not run)", flush=True)
            return 0
        # Short example and Clang lanes end much earlier than the long
        # suites. Finish them first rather than reserving idle worker slots
        # for their entire duration.
        short = [
            ("examples", gcc, [*make, "-j1", gcc_cc, "examples", "EXAMPLE_ARGS=--coverage"]),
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
            options = "--progress --jobs " + str(split["proof"])
            if args.verify_cache:
                options += " --cache-dir " + shlex.quote(str(work / "verification-cache"))
            if args.verify_claims:
                options += " --claim-cache-dir " + shlex.quote(str(work / "verification-claims"))
            if args.audit_verify_claims:
                options += " --audit-claim-cache"
            checks.append(("proof", gcc, [*make, "-j1", gcc_cc, "verify", "VERIFY_ARGS=" + options]))
            if args.verify_large:
                checks.append(("proof-large", gcc, [*make, "-j1", gcc_cc, "verify", "VERIFY_ARGS=" + options + " --large"]))
        if args.verify_large:
            large = checks.pop()
            ok = run_phases(checks, args.jobs, logs, env)
            ok = ok and run_phases([large], args.jobs, logs, env)
        else:
            ok = run_phases(checks, args.jobs, logs, env)
        if not ok:
            return 1
        print("SMOKE PASSED (not a release gate)" if args.smoke else f"RELEASE CHECKS PASSED: {ref}", flush=True)
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
