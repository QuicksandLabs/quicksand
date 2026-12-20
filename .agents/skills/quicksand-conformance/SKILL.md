---
name: quicksand-conformance
description: Use for changes to Quicksand syntax, typing, outcomes, ownership, static analysis, queries, or incremental compilation.
---

# Check a language change

1. Locate the governing rule and examples in `SPEC.md`. Record the expected observations in executable tests. Include a minimal accepted program, a rejected neighbor, and a program that takes the uncommon path.
2. Trace the change through lexing, parsing, name resolution, monomorphization, checks, source spans, diagnostics, and query rows. Verify that formatting parses back to the same program. Check every serialized field on save and restore.
3. Use only executable `TARGETS`, `EXPECT`, and `CHECK` directives in example comments, except for comment-parsing fixtures and short syntax explanations in the README introduction. Use `CompilerCase` in `tests/support.py` to run isolated examples. Compare exit status, stdout, stderr, and the line of failure. Exercise empty inputs, limit boundaries, and changes after a successful proof. A disappearing safety check needs a counterexample that keeps it.
4. Compare a clean build with a warm cache after an edit to a callee, its caller, and an unrelated declaration. Compare output bytes with `--no-cache`, `-j1`, and `-j4`. Check failed builds preserve prior output.
5. For proof or check elimination changes, test both successful replay and rejected evidence. Run `make verify` and keep solver, model and final binary claims separate.
6. Run `make -j4 test`, `make -j4 sanitize`, and `make fuzz FUZZ_CASES=50000`. Reduce failures into stable source cases. Inspect the staged diff and remove all temporary inputs.
