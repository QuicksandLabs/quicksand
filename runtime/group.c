#include "group.h"

static int finish_group(State *s, GroupHome *group) {
    while (group->first) {
        uint64_t handle = group->first;
        group->first = *(uint64_t *)(uintptr_t)handle;
        if (!s->tag) group->join(s, NULL, &handle);
        else {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = group->join(s, NULL, &handle);
            end_cleanup(s, &saved, status);
        }
    }
    *group = (GroupHome){0};
    return (int)s->tag;
}

static int cleanup_group(State *s, Value *out, Value *opaque) {
    (void)out;
    return finish_group(s, (GroupHome *)(void *)opaque);
}

void rt_group_enter(State *s, GroupHome *group, Duty *node, RawThreadJoin join) {
    *group = (GroupHome){.join = join};
    rt_track(s, node, group, cleanup_group);
}

void rt_group_add(State *s, GroupHome *group, uint64_t *handle) {
    (void)s;
    if (group->last) *(uint64_t *)(uintptr_t)group->last = *handle;
    else group->first = *handle;
    group->last = *handle;
    *handle = 0;
}

int rt_group_exit(State *s, GroupHome *group, Duty *node) {
    rt_consume(s, node);
    return finish_group(s, group);
}
