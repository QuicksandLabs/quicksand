#ifndef QS_GROUP_H
#define QS_GROUP_H

#include "runtime.h"
#include "task_layout.h"

typedef int (*NativeThreadJoin)(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *);
typedef struct {
    unsigned char *storage;
    size_t stride;
    NativeThreadJoin join;
} NativeGroupPlan;
typedef struct {
    uint64_t first, last;
    union {
        RawThreadJoin join;
        const NativeGroupPlan *native;
    };
} GroupHome;
_Static_assert(sizeof(NativeGroupPlan) == 3 * WHOLE_SLOT_SIZE, "native group plan layout");

_Static_assert(sizeof(GroupHome) == THREAD_GROUP_BYTES, "native thread group layout");

void rt_group_enter(State *, GroupHome *, Duty *, RawThreadJoin);
void rt_group_enter_native_outcomes(State *, GroupHome *, Duty *, const NativeGroupPlan *);
int rt_group_exit_native_outcomes(State *, GroupHome *, Duty *);
void rt_group_add(State *, GroupHome *, uint64_t *);
int rt_group_exit(State *, GroupHome *, Duty *);

#endif
