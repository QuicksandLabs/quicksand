#include "runtime.h"

static int finish_group(State *s, Value *out, Value *group) {
    (void)out;
    Entry join = (Entry)(uintptr_t)group->stride;
    while (group->bits) {
        Value *link = (Value *)(uintptr_t)group->bits;
        Value handle = number(group->bits);
        group->bits = link->bits;
        if (!s->tag) join(s, NULL, &handle);
        else cleanup_entry(s, join, &handle);
    }
    *group = (Value){0};
    return (int)s->tag;
}

void rt_group_enter(State *s, Value *group, Value *node, Entry join) {
    *group = (Value){.stride = (int64_t)(uintptr_t)join};
    rt_track(s, node, group, finish_group);
}

void rt_group_add(State *s, Value *group, Value *handle) {
    (void)s;
    if (group->length) ((Value *)(uintptr_t)group->length)->bits = handle->bits;
    else group->bits = handle->bits;
    group->length = (int64_t)handle->bits;
    *handle = (Value){0};
}

int rt_group_exit(State *s, Value *group, Value *node) {
    rt_consume(s, node);
    return finish_group(s, NULL, group);
}
