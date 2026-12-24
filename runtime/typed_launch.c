#include "launch.h"
#include "outcome_entry.h"
#include "task_reason.h"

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
    const unsigned char *base = (const unsigned char *)native_diagnostic_plan(item);
    const unsigned char *payload = packet->data;
    bool panic = status == PANIC;
    report_bytes(panic ? "panic" : "err", panic ? 5 : 3);
    report_bytes(" at line ", 9);
    char text[48];
    report_bytes(text, decimal(text, line, false));
    report_bytes(": ", 2);
    report_bytes(base + item->name_offset, item->name_length);
    const NativeDiagnosticField *fields = (const NativeDiagnosticField *)(const void *)(base + item->fields_offset);
    if (item->fields) report_bytes(" {", 2);
    for (unsigned k = 0; k < item->fields; ++k) {
        NativeDiagnosticField f = fields[k];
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
    if (item->fields) report_bytes("}", 1);
    report_bytes("\n", 1);
}

int rt_typed_launch(uintptr_t entry, const NativeDiagnosticPlan *plan, unsigned return_code, Launch layout,
                    uintptr_t *targets) {
    State state;
    launch_state(&state, layout, NULL, targets, NULL);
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
        ReasonPayload reason = reason_native_payload(plan, (unsigned)result.tag, scratch);
        report_native_reason(outcome_tag_family((uint16_t)result.tag), state.line, state.problem, &reason);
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
    if (!launch_release(&state)) {
        report_bytes("qs: runtime storage imbalance\n", sizeof("qs: runtime storage imbalance\n") - 1);
        return 125;
    }
    return code;
}
