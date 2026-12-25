#include "../../runtime/nested_list.c"
#include <assert.h>

#ifndef SNAPSHOT_FAIL
#define SNAPSHOT_FAIL 4
#endif
#ifndef SNAPSHOT_FINAL_DROP
#define SNAPSHOT_FINAL_DROP 0
#endif
#ifndef SNAPSHOT_SPAN
#define SNAPSHOT_SPAN 0
#endif
enum { SOURCE, OLD, NEW, CELLS = 3 };
static _Alignas(uintptr_t) unsigned char lists[3][sizeof(Allocation) + CELLS * sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char children[3][CELLS][sizeof(Allocation) + 8];
static unsigned outer_drops[3], child_drops[3][CELLS], attempts, allocations;
static unsigned first, count, fail;
static Reason diagnostic;

extern unsigned nondet_unsigned(void);
static Allocation *outer(unsigned group) { return (Allocation *)(void *)lists[group]; }
static Allocation *inner(unsigned group, unsigned j) { return (Allocation *)(void *)children[group][j]; }

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    diagnostic = reason;
    assert(reason == E_MEMORY || reason == P_INDEX);
    return reason == P_INDEX ? PANIC : ERROR;
}

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    ++allocations;
    assert(count && bytes == count * sizeof(NestedCell) && allocations == 1);
    return fail == 0 ? NULL : outer(NEW);
}

int rt_clone_unique_packed(State *s, PackedList *dst, const PackedList *src, Type type) {
    (void)s;
    assert(type == (LIST | I32) && !dst->allocation && !dst->length);
    unsigned j = attempts++;
    assert(j < count && first + j < CELLS);
    assert(src->allocation == inner(SOURCE, first + j) && src->length == first + j + 1);
    if (fail == j + 1) return ERROR;
    *dst = (PackedList){inner(NEW,j),src->length};
    return OK;
}

void release_unique_packed(PackedList list) {
    Allocation *owner = list.allocation;
    if (!owner) return;
    if (owner == outer(OLD)) {
        assert(!outer_drops[OLD]);
        ++outer_drops[OLD];
        return;
    }
    if (owner == outer(NEW)) {
        assert(!outer_drops[NEW]);
        ++outer_drops[NEW];
        return;
    }
    if (owner == inner(OLD,0)) {
        assert(!child_drops[OLD][0]);
        ++child_drops[OLD][0];
        return;
    }
    for (unsigned j = 0; j < CELLS; ++j) if (owner == inner(NEW,j)) {
        assert(!child_drops[NEW][j]);
        ++child_drops[NEW][j];
        return;
    }
#if SNAPSHOT_FINAL_DROP
    if (owner == outer(SOURCE)) {
        assert(!outer_drops[SOURCE]);
        ++outer_drops[SOURCE];
        return;
    }
    for (unsigned j = 0; j < CELLS; ++j) if (owner == inner(SOURCE,j)) {
        assert(!child_drops[SOURCE][j]);
        ++child_drops[SOURCE][j];
        return;
    }
#endif
    // The source is never destroyed by snapshot formation.
    assert(false);
}

static unsigned reference_bound(int64_t x, bool relative, unsigned length) {
    int64_t at = relative ? length + x : x;
    if (at <= 0) return 0;
    return at >= length ? length : (unsigned)at;
}

int main(void) {
    PackedList source = {outer(SOURCE), CELLS}, destination = {outer(OLD), 1};
    for (unsigned j = 0; j < CELLS; ++j) {
        nested_cells(source)[j] = (NestedCell){inner(SOURCE,j),j+1};
        inner(SOURCE,j)->references = 41+j;
    }
    nested_cells(destination)[0] = (NestedCell){inner(OLD,0),1};
    unsigned bits = nondet_unsigned();
    unsigned flags = LIST_LEVEL | LIST | I32 |
        ((bits & 1) ? RELATIVE : 0) | ((bits & 2) ? REL_END : 0) |
        ((bits & 4) ? OMIT_START : 0) | ((bits & 8) ? OMIT_END : 0);
    int64_t bounds[2] = {(int)(nondet_unsigned()%7)-2, (int)(nondet_unsigned()%7)-2};
    fail = SNAPSHOT_FAIL;
    bool bad = (bounds[0] < 0 && !(flags & RELATIVE)) || (bounds[1] < 0 && !(flags & REL_END));
    unsigned offset = SNAPSHOT_SPAN ? 1 : 0, length = CELLS-offset;
    unsigned relative_first = flags & OMIT_START ? 0 : reference_bound(bounds[0], flags & RELATIVE,length);
    unsigned end = flags & OMIT_END ? length : reference_bound(bounds[1], flags & REL_END,length);
    first = offset+relative_first;
    count = end > relative_first ? end-relative_first : 0;
    bool fails = !bad && count && fail <= count;
    BorrowedSpan span = {source.allocation->data+offset*sizeof(NestedCell),length};
    int result = SNAPSHOT_SPAN ? rt_snapshot_nested_span(NULL,&destination,&span,bounds,flags) :
                                rt_snapshot_nested_list(NULL,&destination,&source,bounds,flags);
    assert(span.data == source.allocation->data+offset*sizeof(NestedCell) && span.length == length);
    assert(source.allocation == outer(SOURCE) && source.length == CELLS && !outer_drops[SOURCE]);
    for (unsigned j = 0; j < CELLS; ++j)
        assert(nested_cells(source)[j].allocation == inner(SOURCE,j) &&
               nested_cells(source)[j].length == j+1 && !child_drops[SOURCE][j] &&
               inner(SOURCE,j)->references == 41+j);
    if (bad || fails) {
        assert(result == (bad ? PANIC : ERROR));
        assert(destination.allocation == outer(OLD) && destination.length == 1);
        assert(nested_cells(destination)[0].allocation == inner(OLD,0) && !outer_drops[OLD] && !child_drops[OLD][0]);
        assert(allocations == !bad);
        assert(outer_drops[NEW] == (fails && fail > 0));
        for (unsigned j = 0; j < CELLS; ++j)
            assert(child_drops[NEW][j] == (fails && fail > j+1));
        if (bad) assert(diagnostic == P_INDEX);
    } else {
        assert(result == OK && destination.length == count);
        assert(outer_drops[OLD] == 1 && child_drops[OLD][0] == 1);
        if (!count) assert(!destination.allocation && !allocations && !attempts);
        else {
            assert(destination.allocation == outer(NEW) && allocations == 1 && attempts == count);
            for (unsigned j = 0; j < count; ++j)
                assert(nested_cells(destination)[j].allocation == inner(NEW,j) &&
                       nested_cells(destination)[j].length == first+j+1 && !child_drops[NEW][j]);
        }
    }
    // Default checks split each allocation-failure position while
    // preserving symbolic bounds, exact replacement and partial
    // failure cleanup. Surviving-owner destruction has its own
    // nested-list ownership proof; large checks also compose it here.
#if SNAPSHOT_FINAL_DROP
    rt_drop_nested_list(&source);
    rt_drop_nested_list(&destination);
    assert(outer_drops[SOURCE] == 1 && outer_drops[OLD] == 1 && child_drops[OLD][0] == 1);
    for (unsigned j = 0; j < CELLS; ++j) assert(child_drops[SOURCE][j] == 1);
    if (!bad && !fails && count) {
        assert(outer_drops[NEW] == 1);
        for (unsigned j = 0; j < CELLS; ++j) assert(child_drops[NEW][j] == (j < count));
    }
    assert(!source.allocation && !destination.allocation);
#endif
}
