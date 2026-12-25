#define QS_TASK_WORD_PACKETS
#define QS_TASK_WORD_ONLY
#define QS_TASK_MULTI_WORDS
#define QS_TASK_TYPED_DROPS
#define QS_TASK_NATIVE_OUTCOMES
#include "runtime.h"
#define rt_scheduler_open rt_scheduler_open_native_outcomes
#define rt_scheduler_close rt_scheduler_close_native_outcomes
#define rt_task_spawn_word_raw rt_task_spawn_native_word_raw
#define rt_task_await_word_raw rt_task_await_native_word_raw
#define rt_task_await_packet_raw rt_task_await_native_packet_raw
#define rt_task_await_typed_unique_text_raw rt_task_await_native_unique_text_raw
#include "tasks_impl.h"

uint64_t rt_native_outcome_extract(State *s, unsigned char *dst, unsigned capacity) {
    const NativeDiagnosticPacket *packet = native_reason_packet(s->reason);
    if (!packet) return 0;
    const NativeDiagnosticAlternative *item = packet->alternative;
    if (!item || item->payload_bytes > capacity || outcome_tag_family(item->tag) != s->tag) __builtin_trap();
    if (item->payload_bytes && dst != packet->data) __builtin_memcpy(dst, packet->data, item->payload_bytes);
    return ((uint64_t)s->tag << 32) | item->payload_type;
}

unsigned rt_native_outcome_variant(const State *s) {
    const NativeDiagnosticPacket *packet = native_reason_packet(s->reason);
    return packet && packet->alternative ? native_diagnostic_plan(packet->alternative)->physical_variant : 0;
}

int rt_native_outcome_publish(State *s, const NativeDiagnosticPlan *plan, unsigned tag,
                              const unsigned char *payload, unsigned char *storage) {
    const NativeDiagnosticAlternative *item = native_outcome_alternative(plan, tag);
    if (!item) __builtin_trap();
    NativeDiagnosticPacket *packet = (NativeDiagnosticPacket *)(void *)storage;
    if (item->payload_bytes && packet->data != payload) __builtin_memcpy(packet->data, payload, item->payload_bytes);
    s->tag = outcome_tag_family(tag);
    s->problem = s->tag == PANIC ? P_CUSTOM : E_CUSTOM;
    replace_native_reason(&s->reason, plan, tag, storage);
    return (int)s->tag;
}

void rt_native_outcome_take_text(State *s, unsigned char **out, unsigned offset) {
    unsigned char *header;
    if (!take_native_text_field(s->reason, offset, &header)) __builtin_trap();
    release_unique_whole_text(*out);
    *out = header;
}

void rt_native_outcome_take_list(State *s, PackedList *out, unsigned offset) {
    PackedList list;
    if (!take_native_outcome_list_field(s->reason, offset, &list)) __builtin_trap();
    release_unique_packed(*out);
    *out = list;
}

void rt_native_outcome_take_header_rows(State *s,PackedList *out,unsigned offset,const RowLayout *layout) {
    PackedList rows;
    if (!take_native_outcome_list_field(s->reason,offset,&rows)) __builtin_trap();
    release_native_header_rows(*out,layout);
    *out=rows;
}
void rt_native_outcome_take_nested_header_rows(State *s,PackedList *out,unsigned offset,const RowLayout *layout) {
    PackedList rows;
    if (!take_native_outcome_list_field(s->reason,offset,&rows)) __builtin_trap();
    release_nested_header_rows(*out,layout);
    *out=rows;
}
void rt_native_outcome_take_recursive_rows(State *s,PackedList *out,unsigned offset,const RowLayout *layout) {
    PackedList rows;
    if (!take_native_outcome_list_field(s->reason,offset,&rows)) __builtin_trap();
    release_recursive_rows(*out,layout);
    *out=rows;
}

void rt_native_outcome_take_nested_list(State *s, PackedList *out, unsigned offset) {
    PackedList list;
    if (!take_native_outcome_list_field(s->reason, offset, &list)) __builtin_trap();
    release_unique_nested_list(*out);
    *out = list;
}

void rt_native_outcome_take_header_list(State *s, PackedList *out, unsigned offset) {
    PackedList list;
    if (!take_native_outcome_list_field(s->reason, offset, &list)) __builtin_trap();
    release_unique_header_list(*out);
    *out = list;
}

void rt_native_outcome_take_header_list_except(State *s, PackedList *out, unsigned offset, unsigned literal) {
    PackedList list;
    if (!take_native_outcome_list_field(s->reason,offset,&list)) __builtin_trap();
    release_header_list_except(*out,literal);
    *out=list;
}

int rt_native_diagnostics_transfer(State *s, const NativeDiagnosticTarget *target) {
    if (s->reason.form == REASON_NATIVE &&
        (!target || !copy_native_reason(&s->reason, target->primary, target->primary_bytes))) __builtin_trap();
    if (s->secondary.reason.form == REASON_NATIVE &&
        (!target || !copy_native_reason(&s->secondary.reason, target->secondary, target->secondary_bytes))) __builtin_trap();
    return (int)s->tag;
}
