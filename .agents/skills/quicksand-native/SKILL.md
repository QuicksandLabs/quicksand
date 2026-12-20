---
name: quicksand-native
description: Use for Quicksand x86-64, AArch64 and RISC-V lowering, instruction selection, ELF output, runtime helpers, collection layout, allocation, and performance work.
---

# Verify native code

1. Read the target, evaluation, overflow, resource, and layout rules in `SPEC.md`. Establish the reference output and a size or timing baseline before editing. Keep a reference compiler outside the tree under review.
2. Inspect `./qs lower`, `./qs hints cpu`, and `./qs hints size` on the same source. Check x86-64 levels v1 through v4. Set `QS_QEMU` to `qemu-x86_64` for feature masking, and set `QS_QEMU_AARCH64` and `QS_QEMU_RISCV64` for cross execution. Test both missing required features and missing unrelated features.
3. Check ELF load ranges, segment permissions, relocations, stack alignment, saved registers, and instruction reachability. Compare the direct output path with both handwritten ELF cases in `tests/perf/hello.S`. Exercise closed pipes and failed writes.
4. Exercise shared owners, views with positive and negative strides, unique growth, page and direct-block boundaries, allocation failure, cleanup, and recovery. Test lane tails and intermediate overflows. Run `make examples EXAMPLE_ARGS=--coverage` and inspect target-specific checks. Compare actual executables with independent reference calculations.
5. Run `make -j4 test`, `make -j4 sanitize`, and `make fuzz`. Run `make bench` for performance changes. Use matched workloads, repeat trials, verify checksums, and report the machine, target, binary size, and median. Inspect all staged generated-code changes before committing.
