#ifndef QS_LAUNCH_H
#define QS_LAUNCH_H

#include "runtime.h"
#include "cpu.h"
#include "native_machine.h"

typedef struct {
    unsigned flags, slots;
} Launch;

static inline void launch_state(State *s, Launch layout, Machine *machine, uintptr_t *targets, CpuResolver resolve) {
    *s = (State){.limit = MAX_HEAP, .work = INT64_MAX, .cpu = layout.flags & START_CPU_MASK,
                 .stack_limit = layout.flags & ~(STACK_GRANULE - 1u), .machine = machine,
                 .input = layout.flags & START_READER ? (unsigned char *)(targets + layout.slots) : NULL,
                 .facilities = machine ? machine->facilities : 0, .targets = targets};
    if (resolve) resolve(targets, s->facilities);
}

static inline void launch_join(State *s) {
#ifdef QS_THREADS
    if (s->parallel) s->stop_parallel(s);
#else
    (void)s;
#endif
}

static inline bool launch_release(State *s) {
    release_reason_payload(&s->reason);
    release_reason_payload(&s->secondary.reason);
    shutdown_heap(s);
    bool imbalance = s->heap || s->stack || s->mapped;
#ifdef QS_THREADS
    imbalance |= s->team_mapped || s->thread_bytes;
#endif
    return !imbalance;
}

#endif
