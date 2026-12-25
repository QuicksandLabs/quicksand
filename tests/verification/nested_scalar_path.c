#include "../../runtime/nested_list_update.c"
#include <assert.h>

#ifndef NESTED_PATH_PUSH
#define NESTED_PATH_PUSH 0
#endif

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

static _Alignas(uintptr_t) unsigned char outer_mem[sizeof(Allocation)+2*sizeof(NestedCell)];
static _Alignas(uintptr_t) unsigned char child_mem[2][sizeof(Allocation)+3*sizeof(uint32_t)];
static _Alignas(uintptr_t) unsigned char grown_mem[sizeof(Allocation)+4*sizeof(uint32_t)];
static unsigned selected, calls;
static bool refuse;
static Reason diagnostic;
static Allocation *child(unsigned index) { return (Allocation *)(void *)child_mem[index]; }

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    diagnostic = reason;
    assert(reason == P_INDEX || reason == E_MEMORY);
    return reason == P_INDEX ? PANIC : ERROR;
}

/* Model only the separately verified unique packed append contract.
 * The wrapper must select exactly the expected owner and commit the
 * new home only after successful append. */
int rt_push_unique_packed(State *s, PackedList *list, uint64_t bits, Type type) {
    assert(++calls == 1 && list->allocation == child(selected) && list->length == 2);
    assert(type == (LIST | U32) && bits <= UINT32_MAX);
    if (refuse) return failure(s, E_MEMORY);
    list->allocation = (Allocation *)(void *)grown_mem;
    ++list->length;
    return OK;
}

/* The separately verified extension receives the very same owner
 * address for both source and destination, even when it relocates. */
int rt_extend_unique_packed_list(State *s, PackedList *home, const PackedList *source, Type type) {
    assert(++calls == 1 && home == source && home->allocation == child(selected));
    assert(home->length == 2 && type == (LIST | U32));
    if (refuse) return failure(s, E_MEMORY);
    home->allocation = (Allocation *)(void *)grown_mem;
    home->length = 4;
    return OK;
}

/* A distinct child span stays live after a relocating reserve; only the
 * destination handle can change, and failure leaves both unchanged. */
int rt_extend_unique_packed_span(State *s, PackedList *home, const unsigned char *data,
                                 size_t count, Type type) {
    assert(++calls == 1 && home->allocation == child(selected));
    assert(home->length == 2 && data == child(1-selected)->data && count == 2 && type == (LIST | U32));
    if (refuse) return failure(s, E_MEMORY);
    home->allocation = (Allocation *)(void *)grown_mem;
    home->length = 4;
    return OK;
}

static bool valid_index(int64_t index, bool relative, unsigned length) {
    return relative ? index < 0 && index >= -(int64_t)length :
                      index >= 0 && (uint64_t)index < length;
}

int main(void) {
    PackedList list = {(Allocation *)(void *)outer_mem, 2};
    for (unsigned k = 0; k < 2; ++k) {
        nested_cells(list)[k] = (NestedCell){child(k),2};
        child(k)->references = 17+k;
        for (unsigned j = 0; j < 2; ++j)
            store_scalar_cell(child(k)->data + j*sizeof(uint32_t), 10*k+j, U32);
    }
    uint64_t args[] = {nondet_uint64_t(), (uint32_t)nondet_uint64_t(), nondet_uint64_t()};
    unsigned relative = nondet_unsigned() % 4;
    uint64_t flags = LIST | U32 | (UINT64_C(1)<<32) |
                     ((relative & 1) ? UINT64_C(1)<<40 : 0) | ((relative & 2) ? RELATIVE : 0);
    int64_t oi = signed_bits(args[0]), ii = signed_bits(args[2]);
    bool outer_valid = valid_index(oi, relative & 1, 2), inner_valid = valid_index(ii, relative & 2, 2);
    if (outer_valid) selected = (unsigned)(oi + ((relative & 1) ? 2 : 0));
    unsigned inner = inner_valid ? (unsigned)(ii + ((relative & 2) ? 2 : 0)) : 0;
    refuse = nondet_unsigned() % 2;
    int result;
#if NESTED_PATH_PUSH
#if NESTED_PATH_PUSH == 2
    result = rt_extend_nested_scalar_self(NULL,&list,args[0],flags);
#elif NESTED_PATH_PUSH == 3
    result = rt_extend_nested_scalar_span(NULL,&list,child(1-selected)->data,2,args[0],flags);
#else
    result = rt_push_nested_scalar(NULL,&list,args,flags);
#endif
    bool changed = outer_valid && !refuse;
    assert(result == (!outer_valid ? PANIC : refuse ? ERROR : OK));
    assert(calls == outer_valid);
    if (!outer_valid) assert(diagnostic == P_INDEX);
    if (outer_valid && refuse) assert(diagnostic == E_MEMORY);
#else
    result = rt_set_nested_scalar(NULL,&list,args,flags);
    bool changed = outer_valid && inner_valid;
    assert(result == (changed ? OK : PANIC));
    assert(!calls);
    if (!changed) assert(diagnostic == P_INDEX);
#endif
    assert(list.allocation == (Allocation *)(void *)outer_mem && list.length == 2);
    for (unsigned k = 0; k < 2; ++k) {
        bool moved = NESTED_PATH_PUSH && changed && k == selected;
        assert(nested_cells(list)[k].allocation == (moved ? (Allocation *)(void *)grown_mem : child(k)));
        assert(nested_cells(list)[k].length == (moved ? (NESTED_PATH_PUSH >= 2 ? 4 : 3) : 2));
        assert(child(k)->references == 17+k);
        for (unsigned j = 0; j < 2; ++j) {
            bool set = !NESTED_PATH_PUSH && changed && k == selected && j == inner;
            assert(scalar_cell_bits(child(k)->data+j*sizeof(uint32_t), U32) == (set ? args[1] : 10*k+j));
        }
    }
}
