#include "group.h"
#include "task_reason.h"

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

static int cleanup_group(State *s, void *out, void *opaque) {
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

static int finish_native_group(State *s, GroupHome *group) {
    const NativeGroupPlan *plan = group->native;
    while (group->first) {
        uint64_t handle = group->first;
        group->first = *(uint64_t *)(uintptr_t)handle;
        NativeDiagnosticTarget target = native_diagnostic_target(plan->storage, plan->stride,
                                                                 s->reason, s->secondary.reason);
        if (!s->tag) plan->join(s, NULL, &handle, &target);
        else {
            CleanupState saved;
            begin_cleanup(s, &saved);
            int status = plan->join(s, NULL, &handle, &target);
            end_cleanup(s, &saved, status);
        }
    }
    *group = (GroupHome){0};
    return (int)s->tag;
}

static int cleanup_native_group(State *s, void *out, void *opaque) {
    (void)out;
    return finish_native_group(s, opaque);
}

void rt_group_enter_native_outcomes(State *s, GroupHome *group, Duty *node, const NativeGroupPlan *plan) {
    *group = (GroupHome){.native = plan};
    rt_track(s, node, group, cleanup_native_group);
}

int rt_group_exit_native_outcomes(State *s, GroupHome *group, Duty *node) {
    rt_consume(s, node);
    return finish_native_group(s, group);
}
