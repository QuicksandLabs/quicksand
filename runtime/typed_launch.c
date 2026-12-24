#include "launch.h"
#include "outcome_entry.h"
#include "outcome_report.h"

void rt_report_reason(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload);

static inline __attribute__((always_inline)) void report_typed(const NativeRootPlan *plan, uint16_t tag, unsigned line,
                                                               const unsigned char *payload, bool owners) {
    bool panic = outcome_tag_family(tag) == PANIC;
    char text[48];
    report_bytes(NULL, panic ? "panic" : "err", panic ? 5 : 3);
    report_bytes(NULL, " at line ", 9);
    report_bytes(NULL, text, decimal(text, line, false));
    report_bytes(NULL, ": ", 2);
    if (report_failure(NULL, plan, tag, payload, owners)) report_bytes(NULL, "\n", 1);
    else report_bytes(NULL, "invalid root outcome tag\n", sizeof("invalid root outcome tag\n") - 1);
}

static void report_test(const NativeRootPlan *plan, const void *verdict) {
    static const unsigned char end = '\n';
    rt_output_zf(1, verdict, 5);
    rt_output_zf(1, (const unsigned char *)plan + plan->name_offset, plan->name_length);
    rt_output_zf(1, &end, 1);
}

static inline __attribute__((always_inline)) int typed_launch(uintptr_t entry, const NativeRootPlan *plan,
                                                              unsigned return_code, Launch layout, Machine *machine,
                                                              uintptr_t *targets, CpuResolver resolve,
                                                              bool owners, bool test) {
    State state;
    launch_state(&state, layout, machine, targets, resolve);
    if (plan->stack_extra > state.stack_limit) return 125;
    state.stack_limit -= plan->stack_extra;
    size_t size = plan->register_result ? 1 : plan->payload_bytes ? plan->payload_bytes : 1;
    _Alignas(16) unsigned char scratch[size];
    uint64_t success = 0;
    NativeOutcomePair result;
    if (plan->register_result)
        result = ((NativeOutcomeRegisterEntry)entry)(&state, &success, NULL, 0, scratch);
    else {
        result.tag = ((NativeOutcomeIndirectEntry)entry)(&state, &success, NULL, 0, scratch);
        result.payload = success;
    }
    launch_join(&state);
    int code = return_code ? (int)(result.payload & 255u) : 0;
    uint32_t status = (uint32_t)result.tag;
    if (status >= OUTCOME_ERROR_TAG) {
        const unsigned char *payload = plan->register_result ? (const unsigned char *)&result.payload : scratch;
        report_typed(plan, (uint16_t)status, state.line, payload, owners);
        if (owners) release_outcome_cells(payload, outcome_status_owned(result.tag));
        code = 1;
    } else if (status) {
        rt_report_reason(status, state.line, state.problem, &state.reason);
        code = 1;
    }
    if (state.secondary.tag) {
        report_bytes(NULL, "secondary ", 10);
        rt_report_reason(state.secondary.tag, state.secondary.line, state.secondary.problem, &state.secondary.reason);
        if (state.secondary.more) report_bytes(NULL, "additional cleanup failures\n", sizeof("additional cleanup failures\n") - 1);
        code = 1;
    }
    if (test) report_test(plan, status ? "FAIL " : "PASS ");
    if (!launch_release(&state)) {
        report_bytes(NULL, "qs: runtime storage imbalance\n", sizeof("qs: runtime storage imbalance\n") - 1);
        return 125;
    }
    return code;
}

int rt_typed_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned return_code, Launch layout,
                    uintptr_t *targets) {
    return typed_launch(entry, plan, return_code, layout, NULL, targets, NULL, false, false);
}

int rt_typed_owner_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned return_code, Launch layout,
                         uintptr_t *targets) {
    return typed_launch(entry, plan, return_code, layout, NULL, targets, NULL, true, false);
}

static __attribute__((noinline)) int detected_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned mode,
                                                     Launch layout, Machine *machine, uintptr_t *targets,
                                                     CpuResolver resolve) {
    bool test = plan->name_length;
    if (test && mode && !(machine->facilities & mode)) {
        report_test(plan, "SKIP ");
        return 0;
    }
    return typed_launch(entry, plan, !test && mode, layout, machine, targets, resolve, true, test);
}

int rt_typed_test_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned mode, Launch layout,
                         uintptr_t *targets) {
    (void)mode;
    return detected_launch(entry, plan, 0, layout, NULL, targets, NULL);
}

int rt_typed_dispatch_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned mode, Launch layout,
                             uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    machine.facilities = cpu_facilities();
    return detected_launch(entry, plan, mode, layout, &machine, targets, resolve);
}

int rt_typed_processor_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned mode, Launch layout,
                              uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_processor(&machine);
    return detected_launch(entry, plan, mode, layout, &machine, targets, resolve);
}

int rt_typed_machine_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned mode, Launch layout,
                            uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_machine(&machine);
    return detected_launch(entry, plan, mode, layout, &machine, targets, resolve);
}
