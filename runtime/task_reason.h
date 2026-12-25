#ifndef QS_TASK_REASON_H
#define QS_TASK_REASON_H

#include "runtime.h"
#include "native_outcome.h"

static inline __attribute__((always_inline)) void release_legacy_reason(const ReasonPayload *reason) {
    if (reason->view_owner) release((Value){.owner = reason->view_owner});
    else if (!reason->form && reason->count_or_owned) release_whole_text((unsigned char *)reason->address);
}

static inline ReasonPayload reason_header_payload(const unsigned char *header, bool owned) {
    return (ReasonPayload){.address = header, .count_or_owned = header && owned};
}

static inline ReasonPayload move_reason_header(unsigned char **slot) {
    unsigned char *header = *slot;
    *slot = NULL;
    return reason_header_payload(header, true);
}

static inline bool reason_payload_from_value(Value value, ReasonPayload *out) {
    if (value.length < 0 || value.length > MAX_LENGTH ||
        (value.stride != 1 && (value.stride || value.length))) return false;
    *out = (ReasonPayload){.address = data(value), .view_owner = value.owner,
                           .count_or_owned = (uint32_t)value.length, .form = REASON_SPAN};
    return true;
}

static inline ReasonPayload reason_native_payload(const NativeDiagnosticPlan *plan, unsigned tag,
                                                  unsigned char *storage) {
    NativeDiagnosticPacket *packet = (NativeDiagnosticPacket *)(void *)storage;
    packet->alternative = native_outcome_alternative(plan, tag);
    return (ReasonPayload){.address = storage, .form = REASON_NATIVE};
}

static inline const NativeDiagnosticPacket *native_reason_packet(ReasonPayload reason) {
    return reason.form == REASON_NATIVE ? (const NativeDiagnosticPacket *)(const void *)reason.address : NULL;
}

static inline void replace_native_reason(ReasonPayload *reason, const NativeDiagnosticPlan *plan,
                                         unsigned tag, unsigned char *storage) {
    if (reason->form == REASON_NATIVE && reason->address == storage) {
        const NativeDiagnosticAlternative *old = native_reason_packet(*reason)->alternative;
        const NativeDiagnosticAlternative *next = native_outcome_alternative(plan, tag);
        if (!old || !next || old->payload_type != next->payload_type ||
            outcome_tag_family(old->tag) != outcome_tag_family(next->tag)) __builtin_trap();
        *reason = reason_native_payload(plan, tag, storage);
    } else replace_reason_payload(reason, reason_native_payload(plan, tag, storage));
}

/* A native callee already chose its physical alternative when it formed
 * the failure. Preserve that semantic discriminator when forwarding, rather
 * than rebuilding a destruction layout from the nominal tag. */
static inline void return_native_reason(ReasonPayload *reason, const NativeDiagnosticPlan *plan,
                                        unsigned tag, unsigned char *storage) {
    const NativeDiagnosticPacket *actual = native_reason_packet(*reason);
    const NativeDiagnosticAlternative *expected = native_outcome_alternative(plan, tag);
    if (!expected) __builtin_trap();
    if (actual) {
        if (!actual->alternative || actual->alternative->payload_type != expected->payload_type ||
            outcome_tag_family(actual->alternative->tag) != outcome_tag_family(expected->tag) ||
            reason->address != storage) __builtin_trap();
        return;
    }
    if (plan->secondary_bytes) __builtin_trap();
    replace_native_reason(reason, plan, tag, storage);
}

static inline bool copy_native_reason(ReasonPayload *reason, unsigned char *dst, size_t capacity) {
    if (reason->form != REASON_NATIVE) return true;
    const NativeDiagnosticPacket *packet = native_reason_packet(*reason);
    if (!packet || !packet->alternative) return false;
    size_t bytes = native_diagnostic_bytes(packet->alternative->payload_bytes);
    if (!dst || bytes > capacity) return false;
    if (reason->address != dst) __builtin_memcpy(dst, reason->address, bytes);
    reason->address = dst;
    return true;
}

typedef struct __attribute__((may_alias)) {
    unsigned char *header;
} NativeOutcomeTextCell;

_Static_assert(sizeof(NativeOutcomeTextCell) == WHOLE_SLOT_SIZE, "native outcome whole text cell layout");

static inline unsigned char *native_outcome_text_field(const NativeDiagnosticPacket *packet, unsigned offset) {
    const NativeOutcomeTextCell *cell = (const NativeOutcomeTextCell *)(const void *)(packet->data + offset);
    return cell->header;
}

static inline bool take_native_text_field(ReasonPayload reason, unsigned offset, unsigned char **out) {
    const NativeDiagnosticPacket *packet = native_reason_packet(reason);
    if (!packet || !packet->alternative || offset % _Alignof(NativeOutcomeTextCell) ||
        offset > packet->alternative->payload_bytes ||
        packet->alternative->payload_bytes - offset < sizeof(NativeOutcomeTextCell)) return false;
    NativeOutcomeTextCell *cell = (NativeOutcomeTextCell *)(uintptr_t)(packet->data + offset);
    *out = cell->header;
    cell->header = NULL;
    return true;
}

typedef struct __attribute__((may_alias)) {
    Allocation *allocation;
    size_t length;
} NativeOutcomeListCell;

_Static_assert(sizeof(NativeOutcomeListCell) == sizeof(PackedList) &&
               offsetof(NativeOutcomeListCell, length) == offsetof(PackedList, length),
               "native outcome list cell layout");

static inline PackedList native_outcome_list_field(const NativeDiagnosticPacket *packet, unsigned offset) {
    const NativeOutcomeListCell *cell = (const NativeOutcomeListCell *)(const void *)(packet->data + offset);
    return (PackedList){cell->allocation, cell->length};
}

static inline bool take_native_outcome_list_field(ReasonPayload reason, unsigned offset, PackedList *out) {
    const NativeDiagnosticPacket *packet = native_reason_packet(reason);
    if (!packet || !packet->alternative || offset % _Alignof(NativeOutcomeListCell) ||
        offset > packet->alternative->payload_bytes ||
        packet->alternative->payload_bytes - offset < sizeof(NativeOutcomeListCell)) return false;
    NativeOutcomeListCell *cell = (NativeOutcomeListCell *)(uintptr_t)(packet->data + offset);
    *out = (PackedList){cell->allocation, cell->length};
    *cell = (NativeOutcomeListCell){0};
    return true;
}

static inline void drop_native_text_fields(ReasonPayload reason, void (*drop)(unsigned char *)) {
    const NativeDiagnosticPacket *packet = native_reason_packet(reason);
    const NativeDiagnosticAlternative *item = packet->alternative;
    const unsigned char *base = (const unsigned char *)native_diagnostic_plan(item);
    const NativeDiagnosticField *fields = (const NativeDiagnosticField *)(const void *)(base + item->fields_offset);
    for (unsigned k = 0; k < item->fields; ++k) {
        NativeDiagnosticField f = fields[k];
        if (f.drop_kind != NATIVE_DIAGNOSTIC_DROP_TEXT) continue;
        drop(native_outcome_text_field(packet, f.offset));
    }
}

static inline const RowLayout *native_diagnostic_row_layout(const unsigned char *base,NativeDiagnosticField field) {
    size_t offset=(size_t)field.name_offset+field.name_length;
    offset=(offset+_Alignof(RowLayout)-1)&~(size_t)(_Alignof(RowLayout)-1);
    return (const RowLayout *)(const void *)(base+offset);
}

static inline __attribute__((always_inline)) void drop_native_outcome_fields_all(ReasonPayload reason, void (*drop_text)(unsigned char *),
                                               void (*drop_list)(PackedList), void (*drop_nested)(PackedList),
                                               void (*drop_headers)(PackedList), void (*drop_pattern)(PackedList,unsigned),
                                               void (*drop_rows)(PackedList,const RowLayout *)) {
    const NativeDiagnosticPacket *packet = native_reason_packet(reason);
    const NativeDiagnosticAlternative *item = packet->alternative;
    const unsigned char *base = (const unsigned char *)native_diagnostic_plan(item);
    const NativeDiagnosticField *fields = (const NativeDiagnosticField *)(const void *)(base + item->fields_offset);
    for (unsigned k = 0; k < item->fields; ++k) {
        NativeDiagnosticField f = fields[k];
        if (f.drop_kind == NATIVE_DIAGNOSTIC_DROP_TEXT) {
            drop_text(native_outcome_text_field(packet, f.offset));
        } else if (drop_list && f.drop_kind == NATIVE_DIAGNOSTIC_DROP_LIST) {
            drop_list(native_outcome_list_field(packet, f.offset));
        } else if (drop_nested && f.drop_kind == NATIVE_DIAGNOSTIC_DROP_NESTED_LIST) {
            drop_nested(native_outcome_list_field(packet, f.offset));
        } else if (drop_headers && f.drop_kind == NATIVE_DIAGNOSTIC_DROP_HEADER_LIST) {
            drop_headers(native_outcome_list_field(packet, f.offset));
        } else if (drop_pattern && f.drop_kind >= NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE &&
                   f.drop_kind < NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_END) {
            drop_pattern(native_outcome_list_field(packet,f.offset),
                         f.drop_kind-NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE);
        } else if (drop_rows && f.drop_kind==NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS) {
            drop_rows(native_outcome_list_field(packet,f.offset),native_diagnostic_row_layout(base,f));
        }
    }
}

static inline __attribute__((always_inline)) void drop_native_outcome_fields_pattern(ReasonPayload reason, void (*drop_text)(unsigned char *),
                                               void (*drop_list)(PackedList), void (*drop_nested)(PackedList),
                                               void (*drop_headers)(PackedList), void (*drop_pattern)(PackedList,unsigned)) {
    drop_native_outcome_fields_all(reason,drop_text,drop_list,drop_nested,drop_headers,drop_pattern,NULL);
}

static inline __attribute__((always_inline)) void drop_native_outcome_fields_ex(ReasonPayload reason, void (*drop_text)(unsigned char *),
                                               void (*drop_list)(PackedList), void (*drop_nested)(PackedList),
                                               void (*drop_headers)(PackedList)) {
    drop_native_outcome_fields_pattern(reason,drop_text,drop_list,drop_nested,drop_headers,NULL);
}

static inline __attribute__((always_inline)) void drop_native_outcome_fields(ReasonPayload reason,
                                               void (*drop_text)(unsigned char *), void (*drop_list)(PackedList)) {
    drop_native_outcome_fields_ex(reason, drop_text, drop_list, NULL, NULL);
}

static inline NativeDiagnosticTarget native_diagnostic_target(unsigned char *storage, size_t stride,
                                                             ReasonPayload primary, ReasonPayload secondary) {
    NativeDiagnosticTarget result = {0};
    if (!storage || !stride) return result;
    for (unsigned j = 0; j < 4; ++j) {
        unsigned char *slot = storage + j * stride;
        if ((primary.form == REASON_NATIVE && primary.address == slot) ||
            (secondary.form == REASON_NATIVE && secondary.address == slot)) continue;
        if (!result.primary) {
            result.primary = slot;
            result.primary_bytes = stride;
        } else {
            result.secondary = slot;
            result.secondary_bytes = stride;
            break;
        }
    }
    return result;
}

static inline Allocation *reason_payload_owner(const ReasonPayload *reason) {
    if (reason->form) return reason->view_owner;
    return reason->count_or_owned ? whole_text_owner(reason->address) : NULL;
}

static inline bool reason_payload_owns(const ReasonPayload *reason) {
    return reason->view_owner || (!reason->form && reason->count_or_owned);
}

/* Convert only at the remaining legacy catch/report ABI boundary. */
static inline Value reason_payload_value(const ReasonPayload *reason) {
    if (reason->form)
        return (Value){.bits = (uintptr_t)reason->address, .owner = reason->view_owner,
                       .length = reason->count_or_owned, .stride = 1};
    const unsigned char *header = reason->address;
    if (!header) return (Value){0};
    Value result = bytes(header + TEXT_PREFIX, (int64_t)whole_text_length(header));
    result.owner = reason_payload_owner(reason);
    return result;
}

static inline bool capture_reason_header(unsigned problem, ReasonPayload reason, const unsigned char **header) {
    *header = NULL;
    if (reason_payload_owns(&reason)) return false;
    if (!custom_reason(problem)) return true;
    if (!reason.form) {
        *header = reason.address;
        return true;
    }
    // A legacy emitter can still produce a whole static text as a view.
    // The compiler has proved this worker's custom reasons originate in
    // literal headers before admitting the native header-only task layout.
    if ((uintptr_t)reason.address < TEXT_PREFIX) return false;
    const unsigned char *base = reason.address - TEXT_PREFIX;
    if (whole_text_length(base) != reason.count_or_owned) return false;
    *header = base;
    return true;
}


static inline bool capture_native_reason_header(unsigned problem, ReasonPayload reason, const unsigned char **header) {
    if (reason.form == REASON_NATIVE) {
        *header = NULL;
        return false;
    }
    return capture_reason_header(problem, reason, header);
}

#endif
