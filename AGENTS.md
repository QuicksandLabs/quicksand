# Quicksand development rules

- Read the relevant sections and conformance cases in [SPEC.md](SPEC.md) before editing. Trace the behavior from source to machine code. Preserve evaluation order, outcomes, source locations, ownership, authority, and effects. Reject unsupported features explicitly.
- Write C17 with four spaces, braces on the declaration line, descriptive names, and the existing warning flags. Keep generated code and runtime helpers freestanding. Keep code free of ordinary comments. The only exceptions are Frama-C ACSL annotations, executable example expectations and target directives, fixtures testing comment handling, and short explanations of unfamiliar syntax in the README’s language walkthrough.
- Keep x86-64-v3 as the default. Check only features required by reachable instructions and linked helpers. Baseline programs have no processor probe.
- Follow the [performance and deployment goals](SPEC.md#performance-and-deployment-goals). Aim to compile faster than Go and beat optimized Rust, Zig and C on equivalent scalar workloads as well as explicit SIMD workloads. Use `make bench-compile` and `make bench` for relevant changes. Report settings, outputs, median, spread and regressions. Profile hot paths before changing them.
- Keep parsing, checking, code generation and queries incremental and deterministic across worker counts. Test edits to immediate inputs, transitive inputs and unrelated files. Compare clean and cached artifact bytes.
- Keep default binaries independent of libc and the dynamic loader. Check startup instructions and final file sizes against `tests/perf/hello.S` and larger programs. Preserve retries, closed-pipe behavior and failure reporting wherever required.
- Keep scalar collections unboxed. Measure growth, copy, sort, traversal, peak memory and allocation counts. Exercise unique and shared owners, page reuse, remote frees, thread exit, cache locality and NUMA placement.
- Keep a safety check whenever proof is incomplete. Reject unresolved mandatory obligations. Preserve diagnostics on slow paths. Exercise the error path after every optimization. Never advertise verification without an independent check of the required evidence.
- Bound input, nesting, memory, and proof work. Treat cached bytes and editor input as untrusted. Match clean and incremental outputs and diagnostics at one and multiple workers. Key every decision that can change emitted code.
- Follow [quicksand-conformance](.agents/skills/quicksand-conformance/SKILL.md) for language and analysis changes and [quicksand-native](.agents/skills/quicksand-native/SKILL.md) for native code, allocator, and runtime changes.
- Review the staged diff for correctness, maintenance cost, and spec compliance. Run `git diff --cached --check`. For documentation-only edits, check the text, links, and commands; a full compiler gate is not required.

## Development and release checks

- Group related changes into a coherent batch. During development, run the smallest relevant tests, examples, or proof checks that reproduce the intended behavior and failure paths. Add positive, negative, boundary, and regression coverage as you go. This cadence governs the full-suite steps in the linked contributor skills: do not rerun the entire gate for each small edit.
- Before publishing a compiler or runtime batch, validate the exact integrated tree from clean builds with GCC and Clang. Run `make -j4 test`, `make -j4 sanitize`, and `make fuzz FUZZ_CASES=50000` (or the documented equivalent with the same coverage). Run `make examples EXAMPLE_ARGS=--coverage` for language or machine-code changes. Investigate skips, flaky results, sanitizer reports, and regressions; do not count an unavailable check as passed.
- Measure phase times before optimizing the gate. Share immutable build products when compiler, flags, and target match. Run independent test suites, sanitizer work, fuzz shards, and proof jobs concurrently in isolated output and cache directories. Bound worker counts by available CPU and memory, retain deterministic seeds and full case coverage, preserve test fixtures and failure logs, and compare parallel results against a serial reference before relying on them. Never trade coverage or reproducibility for throughput.
- Add small runnable programs under `tests/examples/` for new language behavior, combining features when useful. Use executable expectations and accurate target directives. Include failure or boundary cases when they teach the behavior, and run the example coverage check.

## Formal verification

- Expand Lean proofs for runtime and compiler invariants, starting with changed or high-risk code. State assumptions and bounds, and connect models to implementation decisions through checked replay or conformance tests. Use ESBMC to check concrete C paths within explicit bounds and Frama-C EVA/WP for memory, value, and contract properties. A model proof alone is not a claim about the emitted binary.
- Check proof-sensitive arithmetic and relocation changes with `make verify` and `make verify VERIFY_ARGS=--large` using Lean, ESBMC, Frama-C with EVA and WP, Why3, and Z3. Investigate alarms, timeouts, skipped tools, or open goals; retain the relevant runtime checks and do not advertise an unproved property. Record the exact scope of what was verified.

## Repository hygiene

- Keep temporary work under `build/` or a private temporary directory. Remove it when finished. Commit only required source, tests, build inputs, logo assets, this file, contributor skills, the latest spec, the minimal README with the 0BSD text, and README fixtures used by tests. Never commit binaries, caches, reports, scratch files, or extra documentation.
