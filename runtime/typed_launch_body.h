#include "launch.h"
#include "outcome_entry.h"
#include "native_diagnostic_report.h"

void rt_report_reason(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload);

static void report_bytes(const void *p, size_t n) {
    if (n) rt_output_zf(2, p, n);
}

static void report_native_reason(unsigned status, unsigned line, unsigned problem, const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) {
        rt_report_reason(status, line, problem, reason);
        return;
    }
    const NativeDiagnosticPacket *packet = native_reason_packet(*reason);
    const NativeDiagnosticAlternative *item = packet ? packet->alternative : NULL;
    if (!item || outcome_tag_family(item->tag) != status) {
        report_bytes("qs: invalid native outcome tag\n", sizeof("qs: invalid native outcome tag\n") - 1);
        return;
    }
    bool panic = status == PANIC;
    report_bytes(panic ? "panic" : "err", panic ? 5 : 3);
    report_bytes(" at line ", 9);
    char text[48];
    report_bytes(text, decimal(text, line, false));
    report_bytes(": ", 2);
    NativeDiagnosticText output = {0};
    native_diagnostic_text(&output, packet);
    report_bytes("\n", 1);
}

static inline __attribute__((always_inline)) int native_typed_launch(uintptr_t entry, const NativeDiagnosticPlan *plan, unsigned return_code, Launch layout,
                               uintptr_t *targets, const char *test, Machine *machine, CpuResolver resolve) {
    State state;
    launch_state(&state, layout, machine, targets, resolve);
    // Startup reserved this exact extra interval for the root destination;
    // it is not additional stack credit available to generated functions.
    if (plan->stack_extra > state.stack_limit) return 125;
    state.stack_limit -= plan->stack_extra;
    size_t size = native_diagnostic_bytes(plan->register_result ? WHOLE_SLOT_SIZE : plan->payload_bytes);
    if (plan->secondary_bytes > size) size = plan->secondary_bytes;
    size_t second = plan->secondary_bytes ? plan->secondary_bytes : 1;
    _Alignas(16) unsigned char scratch[size], secondary[second];
    NativeDiagnosticTarget target = {scratch, secondary, size, plan->secondary_bytes};
    unsigned char *payload = scratch + sizeof(NativeDiagnosticPacket);
    uint64_t success = 0;
    NativeOutcomePair result;
    if (plan->register_result)
        result = ((NativeDiagnosticRegisterEntry)entry)(&state, &success, NULL, 0, payload, &target);
    else {
        result.tag = ((NativeDiagnosticIndirectEntry)entry)(&state, &success, NULL, 0, payload, &target);
        result.payload = success;
    }
    launch_join(&state);
    int code = return_code ? (int)(result.payload & 255u) : 0;
    if (result.tag >= OUTCOME_ERROR_TAG) {
        if (plan->register_result) __builtin_memcpy(payload, &result.payload, WHOLE_SLOT_SIZE);
        return_native_reason(&state.reason, plan, (unsigned)result.tag, scratch);
        report_native_reason(outcome_tag_family((uint16_t)result.tag), state.line, state.problem, &state.reason);
        code = 1;
    } else if (result.tag) {
        report_native_reason((unsigned)result.tag, state.line, state.problem, &state.reason);
        code = 1;
    }
    if (state.secondary.tag) {
        report_bytes("secondary ", 10);
        report_native_reason(state.secondary.tag, state.secondary.line, state.secondary.problem, &state.secondary.reason);
        if (state.secondary.more) report_bytes("additional cleanup failures\n", sizeof("additional cleanup failures\n") - 1);
        code = 1;
    }
    if (test) {
        rt_output_zf(1, (const unsigned char *)(code ? "FAIL " : "PASS "), 5);
        size_t length = 0;
        while (test[length]) ++length;
        rt_output_zf(1, (const unsigned char *)test, length);
        rt_output_zf(1, (const unsigned char *)"\n", 1);
    }
    if (!launch_release(&state)) {
        report_bytes("qs: runtime storage imbalance\n", sizeof("qs: runtime storage imbalance\n") - 1);
        return 125;
    }
    return code;
}

int QS_TYPED_LAUNCH(uintptr_t entry, const NativeDiagnosticPlan *plan, unsigned return_code, Launch layout,
                    uintptr_t *targets, const char *test) {
    return native_typed_launch(entry, plan, return_code, layout, targets, test, NULL, NULL);
}

int QS_TYPED_LAUNCH_DETECTED(uintptr_t entry, const NativeDiagnosticPlan *plan, unsigned mode, Launch layout,
                             uintptr_t *targets, const char *test, CpuResolver resolve, unsigned detect) {
    Machine machine;
    if (detect & DETECT_TOPOLOGY) snapshot_machine(&machine);
    else if (detect & DETECT_PROCESSOR) snapshot_processor(&machine);
    else machine.facilities = cpu_facilities();
    if (test && mode && !(machine.facilities & mode)) {
        rt_output_zf(1, (const unsigned char *)"SKIP ", 5);
        size_t length = 0;
        while (test[length]) ++length;
        rt_output_zf(1, (const unsigned char *)test, length);
        rt_output_zf(1, (const unsigned char *)"\n", 1);
        return 0;
    }
    return native_typed_launch(entry, plan, test ? 0 : mode, layout, targets, test, &machine, resolve);
}
