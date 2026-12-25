#include "failure_names.h"
#include <string.h>

void add_failure_type(Failures *failures, OutcomeAlternative item) {
    if (!item.payload) return;
    OutcomeRow *row = &failures->types;
    uint16_t tag;
    if (outcome_row_tag(*row, item, &tag)) return;
    if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
        fatal("typed report row exceeds its tag range");
    OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
    if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
    items[row->count] = item;
    *row = (OutcomeRow){items, row->count + 1};
}

static OutcomeRow payload_types(OutcomeRow row) {
    Failures result = {0};
    for (size_t j = 0; j < row.count; ++j) add_failure_type(&result, row.items[j]);
    return result.types;
}

Failures instance_failures(const Instance *i) {
    return (Failures){plain_reasons(i), payload_types(outcome_result_row(i))};
}

Failures operation_failures(Instruction *op) {
    Failures out = {.reasons = op->reasons};
    unsigned typed = 0, legacy = 0;
    if (op->op == FAIL && typed_outcome_payload(op)) {
        unsigned family = typed_outcome_family(op);
        typed |= typed_outcome_marker(family);
        add_failure_type(&out, (OutcomeAlternative){.payload = typed_outcome_payload(op), .family = family});
    } else if (op->op == INVOKE || op->op == TASK_AWAIT || op->op == THREAD_JOIN ||
               op->op == GROUP_EXIT || op->op == SCHED_CLOSE) {
        if (op->dispatch && op->dispatch->base) {
            Function *contract = op->dispatch->contract;
            legacy |= contract->reason_mask & ((1u << E_CUSTOM) | (1u << P_CUSTOM));
            for (size_t k = 0; k < contract->outcome_row.count; ++k) {
                OutcomeAlternative item = contract->outcome_row.items[k];
                if (!item.payload || !(op->reasons & typed_outcome_marker(item.family))) continue;
                typed |= typed_outcome_marker(item.family);
                add_failure_type(&out, item);
            }
        }
        for (size_t j = 0; j < target_count(op); ++j) {
            Instance *target = target_at(op, j);
            OutcomeRow row = outcome_result_row(target);
            legacy |= target->legacy_custom_mask & (joins_workers(op) ? ERROR_MASK : UINT32_MAX);
            for (size_t k = 0; k < row.count; ++k) {
                OutcomeAlternative item = row.items[k];
                if (!item.payload || (joins_workers(op) && item.family == PANIC)) continue;
                unsigned marker = typed_outcome_marker(item.family);
                if (!(op->reasons & marker)) continue;
                typed |= marker;
                add_failure_type(&out, item);
            }
        }
    }
    out.reasons &= ~(typed & ~legacy);
    return out;
}

Failures without_family(Failures failures, unsigned family) {
    Failures out = {.reasons = failures.reasons & ~family_mask(family)};
    for (size_t j = 0; j < failures.types.count; ++j)
        if (failures.types.items[j].family != family) add_failure_type(&out, failures.types.items[j]);
    return out;
}

bool same_failures(Failures a, Failures b) {
    return a.reasons == b.reasons && outcome_row_same(a.types, b.types);
}

bool failure_escapes(const Instance *i, const Instruction *op, OutcomeAlternative item) {
    uint16_t tag;
    if ((op->handled & typed_outcome_marker(item.family)) || !outcome_row_tag(i->outcome_result, item, &tag))
        return false;
    for (OutcomeUse *use = i->outcome_uses; use; use = use->next)
        if (use->op == op)
            for (size_t j = 0; j < use->handled.count; ++j)
                if (use->handled.items[j].family == item.family &&
                    outcome_matches(use->handled.items[j].payload, item.payload)) return false;
    // The compiled flat catch dispatch also provides exact local
    // evidence for a selectively handled alternative on a direct edge.
    Label *target = op->target;
    for (unsigned depth = 0; target && depth < MAX_DEPTH; ++depth) {
        Instruction *at = i->first;
        while (at && (at->op != LABEL || at->target != target)) at = at->next;
        if (!at) break;
        for (at = at->next; at && (at->op == IF_REASON || at->op == IF_TAG); at = at->next) {
            if (at->op == IF_REASON && typed_outcome_payload(at) == item.payload &&
                typed_outcome_family(at) == item.family) return false;
            if (at->op == IF_TAG && (unsigned)at->a == item.family) return false;
        }
        if (!at || at->op != PROPAGATE) break;
        target = at->target;
    }
    return true;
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
