CC ?= cc
PREFIX ?= /usr/local
CPPFLAGS += -D_XOPEN_SOURCE=700 -Isrc -Ibuild
CFLAGS ?= -O2
WARN = -std=c17 -Wall -Wextra -Wpedantic -Werror -Wformat=2 -Wshadow
THREADS = -pthread
TEST_JOBS ?= 1
FUZZ_JOBS ?= 4
FUZZ_MODE ?= fork
FUZZ_RESULTS ?=
ifneq ($(FUZZ_MODE),fork)
ifneq ($(FUZZ_MODE),exec)
$(error FUZZ_MODE must be fork or exec)
endif
endif
QUICK_TESTS ?= test_compiler test_fuzz_runner test_validation_runner test_verification
QUICK_FUZZ_CASES ?= 256
QUICK_FUZZ_START ?= 0
LEAN ?= lean
HARDEN = -fstack-protector-strong -D_FORTIFY_SOURCE=3 -fPIE
LINK = -pie -Wl,-z,relro,-z,now,-z,noexecstack
RTFLAGS = -Os -ffreestanding -ffunction-sections -fdata-sections -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -fPIC -fvisibility=hidden -ffp-contract=off -mno-red-zone
SRC = $(wildcard src/*.c)
OBJECTS = $(patsubst src/%.c,build/%.o,$(SRC))
SANITIZED = $(patsubst src/%.c,build/san-%.o,$(SRC))
RACE_OBJECTS = $(patsubst src/%.c,build/race-%.o,$(SRC))
RUNTIME = $(patsubst runtime/%.c,build/rt-%.o,$(wildcard runtime/*.c)) build/rt-number_text.o build/linux.o
V3 = $(patsubst build/rt-vector.o,build/v3-vector.o,$(RUNTIME))
TEAM = $(patsubst runtime/%.c,build/mt-%.o,$(wildcard runtime/*.c)) build/rt-number_text.o build/linux.o
TEAM_V3 = $(patsubst build/mt-vector.o,build/mtv3-vector.o,$(TEAM))
PLACED = heap.o team.o thread.o placement.o tasks.o task_word_tasks.o task_words_only.o task_codes_only.o task_headers_only.o task_mixed_values.o task_words_values.o task_product_words.o task_product_codes.o task_product_headers.o task_owned_text.o task_typed_drops.o task_word_typed_drops.o
NUMA = $(filter-out $(addprefix build/rt-,$(PLACED)),$(RUNTIME)) $(addprefix build/numa-,$(PLACED))
NUMA_TEAM = $(filter-out $(addprefix build/mt-,$(PLACED)),$(TEAM)) $(addprefix build/numt-,$(PLACED))
IMAGES = build/base.o build/avx2.o build/team.o build/team_avx2.o \
         build/numa.o build/numa_avx2.o build/numa_team.o build/numa_team_avx2.o

.DELETE_ON_ERROR:
.PHONY: test-c sanitize-c all clean install test sanitize race fuzz fuzz-inproc examples verify bench bench-compile bench-regressions quick quick-unit quick-fuzz quick-proof release-build release-check value-inventory value-free ownership-inventory ownership-static principal-inventory principal-regressions principal-result-gate principal-test-inventory principal-test-result-gate
all: qs

build:
	mkdir -p build

build/mt-%.o: CPPFLAGS += -DQS_THREADS
build/mtv3-vector.o: CPPFLAGS += -DQS_THREADS
build/numa-%.o: CPPFLAGS += -DQS_NUMA
build/numt-%.o: CPPFLAGS += -DQS_NUMA -DQS_THREADS

COMPILE_RUNTIME = $(CC) $(CPPFLAGS) $(WARN) $(RTFLAGS) -DQS_CPU=1 -march=x86-64 -MMD -MP -c $< -o $@

build/rt-%.o: runtime/%.c Makefile | build
	$(COMPILE_RUNTIME)

build/mt-%.o: runtime/%.c Makefile | build
	$(COMPILE_RUNTIME)

build/numa-%.o: runtime/%.c Makefile | build
	$(COMPILE_RUNTIME)

build/numt-%.o: runtime/%.c Makefile | build
	$(COMPILE_RUNTIME)

build/rt-number_text.o: src/number_text.c Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(RTFLAGS) -march=x86-64 -MMD -MP -c $< -o $@

build/v3-vector.o build/mtv3-vector.o: runtime/vector.c Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(RTFLAGS) -DQS_CPU=3 -march=x86-64 -MMD -MP -c $< -o $@

build/rt-vector.o build/rt-sort.o build/v3-vector.o build/rt-probe.o build/rt-native_probe.o \
build/mt-vector.o build/mt-sort.o build/mtv3-vector.o build/mt-probe.o build/mt-native_probe.o: RTFLAGS += -O3

build/linux.o: runtime/linux.S | build
	$(CC) -c $< -o $@

build/base.o: $(RUNTIME)
build/avx2.o: $(V3)
build/team.o: $(TEAM)
build/team_avx2.o: $(TEAM_V3)
build/numa.o: $(NUMA)
build/numa_avx2.o: $(patsubst build/rt-vector.o,build/v3-vector.o,$(NUMA))
build/numa_team.o: $(NUMA_TEAM)
build/numa_team_avx2.o: $(patsubst build/mt-vector.o,build/mtv3-vector.o,$(NUMA_TEAM))

$(IMAGES):
	$(LD) -r --unique='.text.*' --unique='.rodata.*' -o $@ $^

build/pack: src/tools/pack.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(HARDEN) $< $(LINK) -o $@

build/image.h: build/pack $(IMAGES)
	./build/pack $(IMAGES) > $@

build/amd64.o build/san-amd64.o build/race-amd64.o: build/image.h

build/lean_image.h: src/lean/Model.lean | build
	od -An -v -tu1 $< | awk '{for (i = 1; i <= NF; ++i) printf "%s,", $$i; print ""}' > $@

build/lean.o build/san-lean.o build/race-lean.o: build/lean_image.h

build/identity.h: Makefile $(SRC) $(wildcard src/*.h) src/lean/Model.lean src/tools/pack.c $(IMAGES)
	sha256sum $^ | sha256sum | awk '{print "#define QS_ID \"" $$1 "\""}' > $@

build/cache.o build/san-cache.o build/race-cache.o: build/identity.h

build/%.o: src/%.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(HARDEN) $(THREADS) -ffp-contract=off -MMD -MP -c $< -o $@

qs: $(OBJECTS)
	set -e; dest=$$(mktemp ./$@.XXXXXXXX); trap '$(RM) "$$dest"' EXIT; \
	    $(CC) $(CFLAGS) $^ $(LDFLAGS) $(THREADS) $(LINK) -o "$$dest"; \
	    chmod 755 "$$dest"; mv -fT "$$dest" "$@"

install: qs
	install -Dm755 qs "$(DESTDIR)$(PREFIX)/bin/qs"

clean:
	$(RM) -r build qs

build/numeric: tests/numeric.c src/numeric.h src/decimal_integer.h src/types.h src/native_fma.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $< -o $@ -lm

RANGE_TEST = tests/ranges.c src/range_math.c
RANGE_HEADERS = src/compiler.h src/range.h src/types.h src/numeric.h src/digest.h

build/ranges: $(RANGE_TEST) $(RANGE_HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(RANGE_TEST) -o $@

build/branches: tests/branches.c build/relax.o build/core.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $^ -o $@

build/compiler-memory: tests/compiler_memory.c build/core.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $^ -o $@

build/artifacts: tests/artifacts.c build/artifact.o build/risc_decode.o build/risc_float.o build/core.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $^ -o $@

RISC_TEST = risc_encode.o risc_decode.o risc_float.o risc_link.o artifact.o core.o

build/risc-test: tests/risc.c $(addprefix build/,$(RISC_TEST))
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $^ -o $@

X86_TEST = tests/x86.c src/listing.h src/x86.h build/image.h

build/x86-test: $(X86_TEST) build/x86_decode.o build/x86_render.o build/risc_decode.o build/risc_float.o build/listing.o build/core.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $(filter %.c %.o,$^) -o $@

QUARTZ_TEST = tests/quartz.c src/quartz_kernel.c src/quartz_solver.c

build/quartz-test: $(QUARTZ_TEST) src/quartz_linear.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(QUARTZ_TEST) -o $@

build/digest-test: tests/digest.c build/digest.o build/core.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) $^ -o $@

build/heap-layout-test: tests/heap_layout.c src/row_layout.h src/heap_layout.h src/direct_array_layout.h src/types.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $< -o $@

build/heap-layout-sanitize: tests/heap_layout.c src/row_layout.h src/heap_layout.h src/direct_array_layout.h src/types.h Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) -no-pie $< -o $@

SAMPLE_LAYOUT_TEST_HEADERS = src/sample_layout.h src/types.h Makefile

build/sample-layout-test: tests/sample_layout.c $(SAMPLE_LAYOUT_TEST_HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $< -o $@

build/sample-layout-sanitize: tests/sample_layout.c $(SAMPLE_LAYOUT_TEST_HEADERS) | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) -no-pie $< -o $@

quick: quick-unit quick-fuzz quick-proof

quick-unit: qs build/heap-layout-test build/sample-layout-test
	./build/heap-layout-test
	./build/sample-layout-test
	PYTHONPATH=tests python3 -B -m unittest $(QUICK_TESTS)

quick-fuzz: qs
	QS=./qs python3 -B tests/fuzz.py --cases $(QUICK_FUZZ_CASES) --start $(QUICK_FUZZ_START) --jobs $(FUZZ_JOBS)

quick-proof:
	$(LEAN) -DwarningAsError=true tests/verification/Arithmetic.lean

C_TEST_PROGRAMS = quartz-test heap-layout-test sample-layout-test runtime-test team-test placement-test placement-team-test numeric ranges branches compiler-memory x86-test risc-test
TEST_ARTIFACTS = qs $(addprefix build/,$(C_TEST_PROGRAMS)) build/artifacts build/digest-test
C_TEST_RUN = $(addprefix test-c-run-,$(C_TEST_PROGRAMS))

.PHONY: test-c-ready print-test-c $(C_TEST_RUN)
test: test-c
	QS_IMAGE_TEST=build/artifacts python3 -B tests/run_tests.py --jobs $(TEST_JOBS)

test-c-ready: $(TEST_ARTIFACTS)

test-c: $(C_TEST_RUN)

$(C_TEST_RUN): test-c-run-%: test-c-ready
	./build/$*

print-test-c:
	@printf '%s\n' $(C_TEST_PROGRAMS)

SAN = -DQS_AUDIT_NATIVE -O1 -g -fno-omit-frame-pointer -fno-sanitize-recover=all -fsanitize=address,undefined,float-cast-overflow
FUZZ_CASES ?= 10000

build/san-%.o: src/%.c Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -ffp-contract=off -MMD -MP -c $< -o $@

build/qs-sanitize: $(SANITIZED)
	$(CC) $(SAN) $(THREADS) -no-pie $^ -o $@

# Link the same sanitized compiler as the ordinary executable, with its
# entry point renamed solely for a fresh-process test driver.
build/fuzz-main.o: src/main.c Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -ffp-contract=off -Dmain=qs_compiler_main -MMD -MP -c $< -o $@

build/qs-fuzz-fork: tests/fuzz_fork.c $(patsubst build/san-main.o,build/fuzz-main.o,$(SANITIZED))
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

build/qs-fuzz-inproc: tests/fuzz_inproc.c $(patsubst build/san-main.o,build/fuzz-main.o,$(SANITIZED))
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

FUZZ_DRIVER = $(if $(filter fork,$(FUZZ_MODE)),build/qs-fuzz-fork)

build/numeric-sanitize: tests/numeric.c src/numeric.h src/decimal_integer.h src/types.h src/native_fma.h | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) -no-pie $< -o $@ -lm

build/ranges-sanitize: $(RANGE_TEST) $(RANGE_HEADERS) | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) -no-pie $(RANGE_TEST) -o $@

build/branches-sanitize: tests/branches.c build/san-relax.o build/san-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

build/compiler-memory-sanitize: tests/compiler_memory.c build/san-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

build/artifacts-sanitize: tests/artifacts.c build/san-artifact.o build/san-risc_decode.o build/san-risc_float.o build/san-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

build/risc-sanitize: tests/risc.c $(addprefix build/san-,$(RISC_TEST))
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

build/x86-sanitize: $(X86_TEST) build/san-x86_decode.o build/san-x86_render.o build/san-risc_decode.o build/san-risc_float.o build/san-listing.o build/san-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $(filter %.c %.o,$^) -o $@

build/quartz-sanitize: $(QUARTZ_TEST) src/quartz_linear.h | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) -no-pie $(QUARTZ_TEST) -o $@

build/digest-sanitize: tests/digest.c build/san-digest.o build/san-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie $^ -o $@

SANITIZE_TEST_PROGRAMS = quartz-sanitize heap-layout-sanitize sample-layout-sanitize runtime-sanitize team-sanitize placement-sanitize numeric-sanitize ranges-sanitize branches-sanitize compiler-memory-sanitize x86-sanitize risc-sanitize
SANITIZE_ARTIFACTS = $(addprefix build/,$(SANITIZE_TEST_PROGRAMS)) build/qs-sanitize build/artifacts-sanitize build/digest-test build/digest-sanitize
SANITIZE_TEST_RUN = $(addprefix sanitize-c-run-,$(SANITIZE_TEST_PROGRAMS))

.PHONY: sanitize-c-ready print-sanitize-c $(SANITIZE_TEST_RUN)
sanitize: sanitize-c
	QS=build/qs-sanitize QS_IMAGE_TEST=build/artifacts-sanitize QS_DIGEST_TEST=build/digest-sanitize python3 -B tests/run_tests.py --jobs $(TEST_JOBS)

sanitize-c-ready: $(SANITIZE_ARTIFACTS)

sanitize-c: $(SANITIZE_TEST_RUN)

$(SANITIZE_TEST_RUN): sanitize-c-run-%: sanitize-c-ready
	./build/$*

print-sanitize-c:
	@printf '%s\n' $(SANITIZE_TEST_PROGRAMS)

release-build: $(TEST_ARTIFACTS) $(SANITIZE_ARTIFACTS) $(FUZZ_DRIVER)

release-check:
	python3 -B tests/release.py $(RELEASE_ARGS)

fuzz: build/qs-sanitize $(FUZZ_DRIVER)
	QS=build/qs-sanitize python3 -B tests/fuzz.py --cases $(FUZZ_CASES) --jobs $(FUZZ_JOBS) $(if $(FUZZ_DRIVER),--fork-driver $(FUZZ_DRIVER)) $(if $(FUZZ_RESULTS),--results "$(FUZZ_RESULTS)")

FUZZ_START ?= 0
FUZZ_AUDIT ?= 64

fuzz-inproc: build/qs-sanitize build/qs-fuzz-inproc
	QS=build/qs-sanitize python3 -B tests/fuzz.py --cases $(FUZZ_CASES) --start $(FUZZ_START) --jobs $(FUZZ_JOBS) --inproc-driver build/qs-fuzz-inproc --audit $(FUZZ_AUDIT) $(if $(FUZZ_SPLICE),--splice) $(if $(FUZZ_TARGET),--target $(FUZZ_TARGET)) $(if $(FUZZ_REPEAT),--repeat) $(if $(FUZZ_TEST_SEEDS),--test-seeds) $(if $(FUZZ_RUN),--run) $(if $(FUZZ_CROSS),--cross $(FUZZ_CROSS)) $(if $(FUZZ_RESULTS),--results "$(FUZZ_RESULTS)")

examples: qs
	python3 -B tests/example_runner.py $(EXAMPLE_ARGS)

principal-inventory: qs
	python3 -B tests/verification/principal_inventory.py --generated

principal-regressions: qs
	python3 -B tests/verification/principal_inventory.py --generated --baseline tests/verification/principal_inventory_baseline.json

principal-result-gate: qs
	python3 -B tests/verification/principal_inventory.py --generated --baseline tests/verification/principal_inventory_baseline.json --require-zero

principal-test-inventory: qs
	python3 -B tests/verification/principal_test_inventory.py --jobs $(TEST_JOBS) --json build/principal-test-inventory.json

principal-test-result-gate: qs
	python3 -B tests/verification/principal_test_inventory.py --jobs $(TEST_JOBS) --json build/principal-test-inventory.json --require-zero

value-inventory:
	python3 -B tests/verification/value_inventory.py

value-free:
	python3 -B tests/verification/value_inventory.py --require-zero

ownership-inventory:
	python3 -B tests/verification/value_inventory.py --ownership

ownership-static:
	python3 -B tests/verification/value_inventory.py --ownership --require-zero

verify: $(if $(filter --inventory,$(VERIFY_ARGS)),,qs)
	python3 -B tests/verification/run.py $(VERIFY_ARGS)

bench: qs
	python3 -B tests/perf/run.py $(BENCH_ARGS)

bench-regressions: qs
	python3 -B tests/perf/regressions.py $(BENCH_ARGS)

bench-compile: qs
	python3 -B tests/perf/compile.py $(BENCH_ARGS)

RUNTIME_TEST = tests/runtime.c tests/tables.c tests/samples.c tests/trial.c tests/foreign.c $(wildcard runtime/*.c) src/number_text.c runtime/linux.S

RUNTIME_HEADERS = $(wildcard runtime/*.h) src/parallel.h src/table_layout.h src/row_layout.h src/number_text.h src/unicode.h src/text_edit.h src/search.h src/text_view_list_layout.h src/heap_layout.h \
	src/types.h src/numeric.h src/native_fma.h src/native_integer.h src/native_machine.h src/cpu.h src/sample_layout.h \
	src/trial_layout.h src/foreign.h src/task_layout.h src/duty_layout.h src/node_chain.h

build/placement-test: tests/numa.c $(NUMA) $(RUNTIME_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -DQS_NUMA -Iruntime $(filter %.c %.o,$^) -Wl,--wrap=linux_call -o $@

build/placement-team-test: tests/numa.c $(NUMA_TEAM) $(RUNTIME_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) -DQS_NUMA -DQS_THREADS -Iruntime \
	    $(filter %.c %.o,$^) -Wl,--wrap=linux_call -o $@

build/placement-sanitize: tests/numa.c $(filter-out tests/%.c,$(RUNTIME_TEST)) $(RUNTIME_HEADERS) | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie -DQS_NUMA -DQS_THREADS -DQS_ASAN -Iruntime \
	    $(filter %.c %.S,$^) -Wl,--wrap=linux_call -o $@

RACE = -O1 -g -fsanitize=thread -fno-omit-frame-pointer -ffp-contract=off

build/race-%.o: src/%.c Makefile | build
	$(CC) $(CPPFLAGS) $(WARN) $(THREADS) $(RACE) -DQS_AUDIT_NATIVE -MMD -MP -c $< -o $@

build/qs-race: $(RACE_OBJECTS)
	$(CC) $(THREADS) $(RACE) -no-pie $^ -o $@

build/compiler-memory-race: tests/compiler_memory.c build/race-core.o
	$(CC) $(CPPFLAGS) $(WARN) $(THREADS) $(RACE) -no-pie $^ -o $@

race: build/team-race build/compiler-memory-race build/qs-race
	./build/team-race
	./build/compiler-memory-race
	QS=build/qs-race python3 -B -m unittest discover -s tests -p test_inference.py
	QS=build/qs-race python3 -B -m unittest discover -s tests -p test_parallel_imports.py

build/team-race: tests/race.c tests/thread_heap.c tests/parallel.c tests/tasks.c tests/outcome_tasks.c $(filter-out tests/%.c,$(RUNTIME_TEST)) $(RUNTIME_HEADERS) | build
	$(CC) $(CPPFLAGS) $(WARN) $(THREADS) -D_GNU_SOURCE -DQS_THREADS -DQS_TEST_NATIVE_REASON_RELEASE $(RACE) \
	    -no-pie -Iruntime $(filter %.c %.S,$^) -Wl,--wrap=linux_call -o $@

build/team-test build/team-sanitize: CPPFLAGS += -DQS_THREADS -DQS_TEST_NATIVE_REASON_RELEASE
build/team-test build/team-sanitize: tests/thread_heap.c tests/parallel.c tests/tasks.c tests/outcome_tasks.c

build/runtime-test build/team-test: $(RUNTIME_TEST) $(RUNTIME_HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(THREADS) -Iruntime $(filter %.c %.S,$^) -o $@

build/runtime-sanitize build/team-sanitize: $(RUNTIME_TEST) $(RUNTIME_HEADERS) | build
	$(CC) $(CPPFLAGS) $(WARN) $(SAN) $(THREADS) -no-pie -DQS_ASAN -Iruntime $(filter %.c %.S,$^) -o $@

DEPS = $(OBJECTS) $(SANITIZED) build/fuzz-main.o $(RACE_OBJECTS) $(RUNTIME) $(V3) $(TEAM) $(TEAM_V3) $(NUMA) $(NUMA_TEAM)
-include $(sort $(DEPS:.o=.d))
