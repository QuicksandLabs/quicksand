#include "launch.h"
#include "outcome_entry.h"
#include "outcome_root.h"

void rt_report_reason(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload);

static void report_bytes(const void *p, size_t n) {
    if (n) rt_output_zf(2, p, n);
}

static void report_typed(const NativeRootPlan *plan, uint16_t tag, unsigned line, const unsigned char *payload) {
    const unsigned char *base = (const unsigned char *)plan;
    for (unsigned j = 0; j < plan->count; ++j) {
        NativeRootAlternative a = plan->alternatives[j];
        if (a.tag != tag) continue;
        bool panic = outcome_tag_family(tag) == PANIC;
        report_bytes(panic ? "panic" : "err", panic ? 5 : 3);
        report_bytes(" at line ", 9);
        char text[48];
        report_bytes(text, decimal(text, line, false));
        report_bytes(": ", 2);
        report_bytes(base + a.name_offset, a.name_length);
        const NativeRootField *fields = (const NativeRootField *)(const void *)(base + a.fields_offset);
        if (a.fields) report_bytes(" {", 2);
        for (unsigned k = 0; k < a.fields; ++k) {
            NativeRootField f = fields[k];
            if (k) report_bytes(", ", 2);
            report_bytes(base + f.name_offset, f.name_length);
            report_bytes("=", 1);
            uint64_t bits = scalar_cell_bits(payload + f.offset, f.type);
            if (f.type == BOOL) report_bytes(bits ? "true" : "false", bits ? 4 : 5);
            else if (floating(f.type))
                report_bytes(text, real_text(text, real_bits(bits), f.type == F32));
            else {
                bool sign = negative(f.type, bits);
                report_bytes(text, decimal(text, sign ? -bits : bits, sign));
            }
        }
        if (a.fields) report_bytes("}", 1);
        report_bytes("\n", 1);
        return;
    }
    // The compiler verified the row; an unknown tag must not be interpreted
    // as an arbitrary pointer or as a different payload type.
    report_bytes("qs: invalid root outcome tag\n", sizeof("qs: invalid root outcome tag\n") - 1);
}

int rt_typed_launch(uintptr_t entry, const NativeRootPlan *plan, unsigned return_code, Launch layout,
                    uintptr_t *targets) {
    State state;
    launch_state(&state, layout, NULL, targets, NULL);
    // Startup reserved this exact extra interval for the root destination;
    // it is not additional stack credit available to generated functions.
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
    if (result.tag >= OUTCOME_ERROR_TAG) {
        const unsigned char *payload = plan->register_result ? (const unsigned char *)&result.payload : scratch;
        report_typed(plan, (uint16_t)result.tag, state.line, payload);
        code = 1;
    } else if (result.tag) {
        rt_report_reason((unsigned)result.tag, state.line, state.problem, &state.reason);
        code = 1;
    }
    if (state.secondary.tag) {
        report_bytes("secondary ", 10);
        rt_report_reason(state.secondary.tag, state.secondary.line, state.secondary.problem, &state.secondary.reason);
        if (state.secondary.more) report_bytes("additional cleanup failures\n", sizeof("additional cleanup failures\n") - 1);
        code = 1;
    }
    if (!launch_release(&state)) {
        report_bytes("qs: runtime storage imbalance\n", sizeof("qs: runtime storage imbalance\n") - 1);
        return 125;
    }
    return code;
}
