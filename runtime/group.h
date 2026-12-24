#ifndef QS_GROUP_H
#define QS_GROUP_H

#include "runtime.h"
#include "task_layout.h"

typedef struct {
    uint64_t first, last;
    RawThreadJoin join;
} GroupHome;

_Static_assert(sizeof(GroupHome) == THREAD_GROUP_BYTES, "native thread group layout");

void rt_group_enter(State *, GroupHome *, Duty *, RawThreadJoin);
void rt_group_add(State *, GroupHome *, uint64_t *);
int rt_group_exit(State *, GroupHome *, Duty *);

#endif
