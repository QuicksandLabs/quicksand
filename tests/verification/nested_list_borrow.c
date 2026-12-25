#include "../../runtime/nested_list.c"
#include <assert.h>

#ifndef NESTED_BORROW_SPAN
#define NESTED_BORROW_SPAN 0
#endif

extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation)+3*sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char children[3][sizeof(Allocation)+8];
static Reason diagnostic;

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    diagnostic = reason;
    assert(reason == P_INDEX);
    return PANIC;
}

static unsigned bound(int64_t value, bool relative, unsigned length) {
    int64_t at = relative ? (int64_t)length + value : value;
    return at < 0 ? 0 : at > length ? length : (unsigned)at;
}

int main(void) {
    unsigned length = nondet_unsigned() % 4;
    PackedList source = {length ? (Allocation *)(void *)storage : NULL,length};
    for (unsigned j = 0; j < length; ++j) {
        Allocation *child = (Allocation *)(void *)children[j];
        nested_cells(source)[j] = (NestedCell){child,j+1};
        child->references = 31+j;
    }
    BorrowedSpan dst = {(const unsigned char *)children[0],9};
    unsigned bits = nondet_unsigned();
    unsigned flags = LIST_LEVEL | LIST | I32 |
        ((bits & 1) ? RELATIVE : 0) | ((bits & 2) ? REL_END : 0) |
        ((bits & 4) ? OMIT_START : 0) | ((bits & 8) ? OMIT_END : 0);
    int64_t bounds[] = {(int)(nondet_unsigned()%7)-2,(int)(nondet_unsigned()%7)-2};
    bool bad = (bounds[0] < 0 && !(flags & RELATIVE)) || (bounds[1] < 0 && !(flags & REL_END));
    unsigned offset = NESTED_BORROW_SPAN ? nondet_unsigned() % (length+1) : 0;
    unsigned available = length-offset;
    BorrowedSpan parent = {length ? source.allocation->data+offset*sizeof(NestedCell) : NULL,available};
    unsigned first = flags & OMIT_START ? 0 : bound(bounds[0],flags & RELATIVE,available);
    unsigned end = flags & OMIT_END ? available : bound(bounds[1],flags & REL_END,available);
    int result = NESTED_BORROW_SPAN ? rt_borrow_nested_span(NULL,&dst,&parent,bounds,flags) :
                                    rt_borrow_nested_list(NULL,&dst,&source,bounds,flags);
    assert(parent.data == (length ? source.allocation->data+offset*sizeof(NestedCell) : NULL));
    assert(parent.length == available);
    assert(source.length == length && source.allocation == (length ? (Allocation *)(void *)storage : NULL));
    for (unsigned j=0; j<length; ++j) {
        Allocation *child = (Allocation *)(void *)children[j];
        assert(nested_cells(source)[j].allocation == child && nested_cells(source)[j].length == j+1);
        assert(child->references == 31+j);
    }
    if (bad) {
        assert(result == PANIC && diagnostic == P_INDEX);
        assert(dst.data == (const unsigned char *)children[0] && dst.length == 9);
    } else {
        assert(result == OK && dst.length == (end > first ? end-first : 0));
        assert(dst.data == (length ? source.allocation->data+(offset+first)*sizeof(NestedCell) : NULL));
    }
}
