#include "failure_names.h"
#include "outcomes.h"
#include <string.h>

void add_failure_type(Failures *failures, OutcomeAlternative item) {
    add_outcome_alternative(&failures->types, item);
}

static OutcomeRow payload_types(OutcomeRow row) {
    OutcomeRow types = {0};
    for (size_t j = 0; j < row.count; ++j)
        if (row.items[j].payload) add_outcome_alternative(&types, row.items[j]);
    return types;
}

Failures instance_failures(const Instance *i) {
    return (Failures){plain_reasons(i), payload_types(outcome_result_row(i))};
}

Failures operation_failures(Instruction *op) {
    Failures out = {.reasons = op->reasons};
    if (op->op == FAIL && typed_outcome_payload(op)) {
        out.reasons &= ~OUTCOME_MARKERS;
        add_outcome_alternative(&out.types, (OutcomeAlternative){.payload = typed_outcome_payload(op),
                                                                 .family = typed_outcome_family(op)});
    } else if (outcome_edge(op)) {
        // Without a typed failure the markers can only stand for text.
        out.types = payload_types(call_outcomes(op));
        if (out.types.count) out.reasons &= ~OUTCOME_MARKERS | call_text_failures(op);
    }
    return out;
}

Failures without_family(Failures failures, unsigned family) {
    Failures out = {.reasons = failures.reasons & ~family_mask(family)};
    for (size_t j = 0; j < failures.types.count; ++j)
        if (failures.types.items[j].family != family) add_outcome_alternative(&out.types, failures.types.items[j]);
    return out;
}

bool same_failures(Failures a, Failures b) {
    return a.reasons == b.reasons && outcome_row_same(a.types, b.types);
}

bool failure_escapes(const Instance *i, const Instruction *op, OutcomeAlternative item) {
    uint16_t tag;
    return !(op->handled & typed_outcome_marker(item.family)) && outcome_row_tag(i->outcome_result, item, &tag);
}

static void add_name(Buffer *out, const char *separator, const char *name) {
    if (out->size) append(out, separator, strlen(separator));
    append(out, name, strlen(name));
}

const char *declared_failures(Failures failures, unsigned family) {
    Buffer out = {0};
    for (Reason reason = P_OVERFLOW; reason < R_ABSENT; ++reason)
        if (failures.reasons & family_mask(family) & (1u << reason)) add_name(&out, " | ", reason_name(reason));
    for (size_t j = 0; j < failures.types.count; ++j)
        if (failures.types.items[j].family == family)
            add_name(&out, " | ", type_string(failures.types.items[j].payload));
    append(&out, "", 1);
    return (const char *)out.data;
}

const char *listed_failures(Failures failures) {
    Buffer out = {0};
    for (Reason reason = P_OVERFLOW; reason < R_COUNT; ++reason) {
        if (!(failures.reasons & (1u << reason))) continue;
        add_name(&out, ", ", reason == R_ABSENT ? "none" : reason == E_CUSTOM ? "err(str)" :
                             reason == P_CUSTOM ? "panic(str)" : reason_name(reason));
    }
    for (size_t j = 0; j < failures.types.count; ++j) {
        OutcomeAlternative item = failures.types.items[j];
        add_name(&out, ", ", format("%s(%s)", item.family == PANIC ? "panic" : "err", type_string(item.payload)));
    }
    append(&out, "", 1);
    return (const char *)out.data;
}
