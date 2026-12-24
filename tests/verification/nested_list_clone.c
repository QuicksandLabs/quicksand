#include "../../runtime/runtime.h"
#include "../../runtime/nested_list.c"
#include <assert.h>

#ifndef CLONE_FAILURE
#define CLONE_FAILURE 3
#endif

enum { SOURCE = 0, OLD = 1, NEW = 2 };
static _Alignas(uintptr_t) unsigned char lists[3][sizeof(Allocation) + 2*sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char children[3][2][sizeof(Allocation) + 8];
static unsigned outer_drops[3], child_drops[3][2], attempts;

static Allocation *outer(unsigned n) { return (Allocation *)(void *)lists[n]; }
static Allocation *inner(unsigned n, unsigned j) { return (Allocation *)(void *)children[n][j]; }

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == E_MEMORY);
    return ERROR;
}

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    assert(bytes == 2 * sizeof(NestedCell));
    return CLONE_FAILURE == 0 ? NULL : outer(NEW);
}

int rt_clone_unique_packed(State *s, PackedList *dst, const PackedList *src, Type type) {
    (void)s;
    assert(type == (LIST | I32) && !dst->allocation && !dst->length);
    unsigned j = attempts++;
    assert(j < 2 && src->allocation == inner(SOURCE, j) && src->length == j+1);
    if (CLONE_FAILURE == j + 1) return ERROR;
    *dst = (PackedList){inner(NEW,j),src->length};
    return OK;
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    for (unsigned i = 0; i < 3; ++i) {
        if (list.allocation == outer(i)) {
            assert(!outer_drops[i]);
            ++outer_drops[i];
            return;
        }
        for (unsigned j = 0; j < 2; ++j)
            if (list.allocation == inner(i,j)) {
                assert(!child_drops[i][j]);
                ++child_drops[i][j];
                return;
            }
    }
    assert(false);
}

int main(void) {
    PackedList source = {outer(SOURCE),2}, destination = {outer(OLD),1};
    for (unsigned j = 0; j < source.length; ++j)
        nested_cells(source)[j] = (NestedCell){inner(SOURCE,j),j+1};
    nested_cells(destination)[0] = (NestedCell){inner(OLD,0),1};
    int result=rt_clone_nested_list(NULL,&destination,&source,LIST_LEVEL|LIST|I32);
    assert(source.allocation == outer(SOURCE) && source.length == 2 && !outer_drops[SOURCE]);
    for (unsigned j = 0; j < 2; ++j) assert(nested_cells(source)[j].allocation == inner(SOURCE,j) &&
                                               nested_cells(source)[j].length == j+1 && !child_drops[SOURCE][j]);
    if (CLONE_FAILURE != 3) {
        assert(result == ERROR && destination.allocation == outer(OLD) && destination.length == 1);
        assert(nested_cells(destination)[0].allocation == inner(OLD,0) && !outer_drops[OLD] && !child_drops[OLD][0]);
        assert(outer_drops[NEW] == (CLONE_FAILURE != 0));
        assert(child_drops[NEW][0] == (CLONE_FAILURE == 2) && !child_drops[NEW][1]);
    } else {
        assert(result == OK && destination.allocation == outer(NEW) && destination.length == 2);
        assert(outer_drops[OLD] == 1 && child_drops[OLD][0] == 1);
        for (unsigned j = 0; j < 2; ++j) assert(nested_cells(destination)[j].allocation == inner(NEW,j) &&
                                                nested_cells(destination)[j].length == j+1 && !child_drops[NEW][j]);
    }
    rt_drop_nested_list(&source);
    rt_drop_nested_list(&destination);
    assert(outer_drops[SOURCE] == 1 && outer_drops[OLD] == 1);
    assert(child_drops[SOURCE][0] == 1 && child_drops[SOURCE][1] == 1 && child_drops[OLD][0] == 1);
    assert(!source.allocation && !destination.allocation);
}
