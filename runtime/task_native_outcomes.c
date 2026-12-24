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
