#include "pages.h"
#include "node_chain.h"
#include "group.h"
#include "text_edit_api.h"
#include "header_list_api.h"
#include "nested_list_api.h"
#include "task_reason.h"
#include "argument_layout.h"
#include "text_repeat_layout.h"
#include "unit_scale.h"
#include "cpu.h"
#include "scalar_cell.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#undef R_OK

int rt_store_replaced_spans(State *, Value *, const TextBytes *);
int rt_get(State *, Value *, Value *, Value *, unsigned);
Value *rt_list_path(State *, Value *, Value *, unsigned, Type);
int rt_set(State *, Value *, Value *, Value *, unsigned);
int rt_format(State *, Value *, Value *, Value *, unsigned);
int rt_format_parts(State *, Value *, Value *, Value *, unsigned, const unsigned char *);
int rt_format_parts_plain(State *, Value *, Value *, Value *, unsigned, const unsigned char *);
int rt_extend(State *, Value *, Value *, Value *, unsigned);
int rt_pop(State *, Value *, Value *, Value *, unsigned);
int rt_insert(State *, Value *, Value *, Value *, unsigned);
int rt_remove(State *, Value *, Value *, Value *, unsigned);
int rt_input(State *, Value *, Value *, Value *, unsigned);
void rt_catch(State *, Value *);
int rt_fail(State *, Value *, Value *, Value *, unsigned);
int rt_reverse(State *, Value *, Value *, Value *, unsigned);
void rt_move(State *, Value *, Value *);
int rt_reserve_default(State *, size_t, Frame *);
int rt_reserve(State *, size_t, Frame *, const Limits *);
int rt_leave(State *, Value *, size_t);
void foreign_tests(void);
typedef int Operation(State *, Value *, Value *, Value *, unsigned);
Operation rt_sort8, rt_sort16, rt_sort32, rt_sort64, rt_sort_text;
Operation rt_view_list, rt_view_at;
Operation rt_transcode, rt_set16, rt_case;
typedef ScalarNumber SplitSum(State *, const unsigned char *, size_t, unsigned);
#define SUM_PROTOTYPES(name) SplitSum rt_split_##name, rt_split4_##name
SUM_PROTOTYPES(i8);
SUM_PROTOTYPES(u8);
SUM_PROTOTYPES(i16);
SUM_PROTOTYPES(u16);
SUM_PROTOTYPES(i32);
SUM_PROTOTYPES(u32);
SUM_PROTOTYPES(i64);
SUM_PROTOTYPES(u64);
SUM_PROTOTYPES(wrap8);
SUM_PROTOTYPES(wrap16);
SUM_PROTOTYPES(wrap32);
SUM_PROTOTYPES(wrap64);
SUM_PROTOTYPES(f32);
SUM_PROTOTYPES(f64);
#undef SUM_PROTOTYPES

typedef ScalarNumber PackedSum(State *, const unsigned char *, size_t);
typedef uint64_t PackedWrap(State *, const unsigned char *, size_t, unsigned);
#define PACKED_SUM_PROTOTYPES(name) PackedSum rt_sum_packed_##name
PACKED_SUM_PROTOTYPES(i8);
PACKED_SUM_PROTOTYPES(u8);
PACKED_SUM_PROTOTYPES(i16);
PACKED_SUM_PROTOTYPES(u16);
PACKED_SUM_PROTOTYPES(i32);
PACKED_SUM_PROTOTYPES(u32);
PACKED_SUM_PROTOTYPES(i64);
PACKED_SUM_PROTOTYPES(u64);
PACKED_SUM_PROTOTYPES(f32);
PACKED_SUM_PROTOTYPES(f64);
#undef PACKED_SUM_PROTOTYPES
PackedWrap rt_wrap_packed8, rt_wrap_packed16, rt_wrap_packed32, rt_wrap_packed64;
PackedWrap rt_narrow_packed8, rt_narrow_packed16, rt_narrow_packed32, rt_narrow_packed64;


static uint64_t seed = 0x91ec17210967ull;

static int switch_frames(State *s, Value *dst, Value *args, Value *exchange) {
    assert(!args && exchange->bits == 4 && !exchange->length);
    Frame *parent = s->frame;
    size_t base = s->stack;
    assert(base == 128 + tail_bytes(4));
    for (unsigned step = 0; step < 5000; ++step) {
        Frame current;
        Value values[4] = {0};
        assert(!rt_reserve_default(s, 320, &current));
        assert(current.parent == parent && current.entry_stack == base);
        assert(!allocate_value(s, &values[1], 7, STR));
        data(values[1])[0] = (uint8_t)step;
        values[2] = (Value){.bits = step};
        if (step) {
            assert(exchange->length == 3);
            assert(data(exchange[1])[0] == (uint8_t)(step - 1));
            assert(exchange[2].bits == step - 1);
            if (step & 1) values[3] = retain(exchange[1]);
            else {
                Value next[6];
                rt_tail_enter(next, exchange + 1, 3, 6, exchange);
                assert(!exchange->length && !next[0].owner && !next[4].bits && !next[5].owner);
                assert(next[2].bits == step - 1 && exclusive_owner(next[1].owner));
                values[3] = next[1];
                release(next[3]);
            }
        }
        if (!step) {
            assert(rt_tail_leave(s, values, 4, exchange, values + 1, 4) == PANIC);
            assert(s->problem == P_STACK && s->frame == &current && !exchange->length);
            rt_catch(s, NULL);
        }
        assert(!rt_tail_leave(s, values, 4, exchange, values + 1, 3));
        assert(!values[1].owner && !values[2].bits && !values[3].owner);
        assert(s->frame == parent && s->stack == base);
    }
    *dst = retain(exchange[3]);
    return OK;
}

static void receiver_arguments(void) {
    State s = {.limit = MAX_HEAP};
    for (unsigned j = 0; j < 4096; ++j) {
        Value args[4] = {0}, frame[7];
        memset(frame, 0xa5, sizeof(frame));
        assert(!allocate_value(&s, args, 32, LIST | I32));
        assert(!allocate_value(&s, args + 1, 6, STR));
        args[0].length = 32;
        memset(data(args[0]), (int)(j & 255), 32 * sizeof(int32_t));
        args[2] = (Value){.bits = j};
        args[3] = retain(args[1]);
        Value saved = j & 1 ? retain(args[0]) : (Value){0};
        rt_take_arguments(frame, args, 4, 7);
        for (size_t k = 0; k < 4; ++k)
            assert(!args[k].bits && !args[k].length && !args[k].stride && !args[k].owner);
        assert(!frame[0].owner && !frame[5].bits && !frame[6].owner);
        assert(frame[1].length == 32 && exclusive_owner(frame[1].owner) == !(j & 1));
        assert(data(frame[1])[31 * sizeof(int32_t)] == (uint8_t)j);
        assert(frame[2].owner == frame[4].owner && !exclusive_owner(frame[2].owner));
        assert(frame[3].bits == j);
        rt_move(&s, &frame[1], &frame[1]);
        assert(frame[1].length == 32);
        release(saved);
        rt_move(&s, frame + 2, frame + 1);
        assert(!frame[1].owner && !frame[1].length && !frame[1].bits && !frame[1].stride);
        assert(frame[2].length == 32 && exclusive_owner(frame[2].owner) && exclusive_owner(frame[4].owner));
        rt_move(&s, frame + 2, frame + 4);
        assert(!frame[4].owner && exclusive_owner(frame[2].owner));
        release(frame[2]);
        release(frame[4]);
        assert(!s.heap);
    }
    shutdown_heap(&s);
}

static int word_switch_frames(State *s, uint64_t *dst, const uint64_t *args, uint64_t *exchange) {
    assert(args[0] == 17 && args[1] == UINT64_MAX && args[2] == 31);
    Frame *parent = s->frame;
    const size_t base = s->stack;
    assert(base == 128 + word_tail_bytes(4));
    for (unsigned j = 0; j < 5000; ++j) {
        Frame current;
        assert(!rt_reserve_default(s, 320, &current));
        const uint64_t *input = j ? exchange : args;
        uint64_t n = input[0] + 1, b = input[1], c = input[2];
        exchange[0] = n;
        exchange[1] = b;
        exchange[2] = c;
        if (!j) {
            assert(failure(s, P_INDEX) == PANIC);
            assert(rt_word_tail_leave(s, NULL, 0) == PANIC && s->frame == &current);
            rt_catch(s, NULL);
        }
        assert(!rt_word_tail_leave(s, NULL, 0));
        assert(s->frame == parent && s->stack == base);
    }
    assert(exchange[1] == UINT64_MAX && exchange[2] == 31);
    *dst = exchange[0];
    return OK;
}

static void word_tail_limits(void) {
    State s = {.limit = MAX_HEAP};
    Frame root;
    uint64_t args[] = {17, UINT64_MAX, 31}, result = 0;
    assert(!rt_reserve_default(&s, 128, &root));
    assert(rt_word_tail_begin(&s, &result, args, word_switch_frames, 0) == PANIC);
    rt_catch(&s, NULL);
    assert(rt_word_tail_begin(&s, &result, args, word_switch_frames, UINT32_MAX) == PANIC);
    rt_catch(&s, NULL);
    root.stack_limit = 127 + word_tail_bytes(4);
    assert(rt_word_tail_begin(&s, &result, args, word_switch_frames, 4) == PANIC);
    rt_catch(&s, NULL);
    root.stack_limit = 128 + word_tail_bytes(4) + 320;
    assert(!rt_word_tail_begin(&s, &result, args, word_switch_frames, 4));
    assert(s.frame == &root && s.stack == 128 && result == 5017);
    assert(!rt_leave_empty(&s));
    assert(!s.stack && !s.heap && !s.frame);
    shutdown_heap(&s);
}

/* Compiler-shaped exchange entries: the scalar words never double as
 * owning cells. An unsuccessful next frame leaves both staged strings
 * for the wrapper's fixed typed destructor. */
static int native_text_tail_frames(State *s, uint64_t *dst, const uint64_t *args,
                                   uint64_t *exchange, unsigned char *payload,
                                   const NativeDiagnosticTarget *diagnostics) {
    (void)payload;
    (void)diagnostics;
    unsigned char **owners = (unsigned char **)(exchange + 3);
    assert(!owners[0] && !owners[1]);
    Frame *root = s->frame;
    size_t base = s->stack;
    assert(base == 128 + native_owned_text_tail_bytes(4, 2));
    for (unsigned j = 0; j < 100; ++j) {
        Frame from;
        assert(!rt_reserve_default(s, 320, &from));
        assert(!rt_unique_clone_native_text(s, owners, (const unsigned char *)"one", 3));
        assert(!rt_unique_clone_native_text(s, owners + 1, (const unsigned char *)"two", 3));
        exchange[0] = j;
        exchange[1] = (uintptr_t)owners;
        exchange[2] = (uintptr_t)(owners + 1);
        assert(!rt_word_tail_leave(s, NULL, 0));
        assert(s->frame == root && s->stack == base);
        Frame to;
        if (args[0] && j == 99) {
            assert(rt_reserve_default(s, 321, &to) == PANIC);
            return PANIC;
        }
        assert(!rt_reserve_default(s, 320, &to));
        unsigned char *first = NULL, *second = NULL;
        rt_move_unique_whole_text(&first, (unsigned char **)(uintptr_t)exchange[1]);
        rt_move_unique_whole_text(&second, (unsigned char **)(uintptr_t)exchange[2]);
        assert(!owners[0] && !owners[1] && exchange[0] == j);
        assert(!memcmp(whole_text_chars(first), "one", 3));
        assert(!memcmp(whole_text_chars(second), "two", 3));
        rt_drop_unique_whole_text(&first);
        rt_drop_unique_whole_text(&second);
        assert(!rt_leave_empty(s) && !s->heap && s->stack == base);
    }
    *dst = 99;
    return OK;
}

static void native_text_tail_limits(void) {
    State s = {.limit = MAX_HEAP};
    Frame root;
    uint64_t args[] = {0}, result = 0;
    unsigned layout = 4 | (2u << 16);
    assert(!rt_reserve_default(&s, 128, &root));
    root.stack_limit = 127 + native_owned_text_tail_bytes(4, 2);
    assert(rt_native_text_outcome_tail_begin(&s, &result, args, native_text_tail_frames,
                                             NULL, NULL, layout) == PANIC);
    assert(s.problem == P_STACK && !s.heap && s.stack == 128);
    rt_catch(&s, NULL);
    root.stack_limit = 128 + native_owned_text_tail_bytes(4, 2) + 320;
    assert(!rt_native_text_outcome_tail_begin(&s, &result, args, native_text_tail_frames,
                                              NULL, NULL, layout));
    assert(result == 99 && !s.heap && s.stack == 128);
    args[0] = 1;
    assert(rt_native_text_outcome_tail_begin(&s, &result, args, native_text_tail_frames,
                                             NULL, NULL, layout) == PANIC);
    assert(s.problem == P_STACK && !s.heap && s.stack == 128 && s.frame == &root);
    rt_catch(&s, NULL);
    assert(!rt_leave_empty(&s) && !s.stack && !s.heap && !s.frame);
    shutdown_heap(&s);
}

static int native_collection_tail_frames(State *s, uint64_t *dst, const uint64_t *args,
                                         uint64_t *exchange, unsigned char *payload,
                                         const NativeDiagnosticTarget *diagnostics) {
    (void)payload;
    (void)diagnostics;
    unsigned char **text = (unsigned char **)(exchange + 3);
    PackedList *list = (PackedList *)(void *)(exchange + 4);
    assert(!*text && !list->allocation && !list->length);
    Frame *root = s->frame;
    size_t base = s->stack;
    assert(base == 128 + native_owned_text_tail_bytes(4, 3));
    for (unsigned j = 0; j < 100; ++j) {
        Frame from;
        assert(!rt_reserve_default(s, 320, &from));
        PackedList taken = {0};
        if (j) {
            assert(exchange[1] == (uintptr_t)*text && exchange[2] == (uintptr_t)list);
            assert(!memcmp(whole_text_chars(*text), "next", 4));
            rt_move_unique_packed(&taken, list);
            assert(!list->allocation && !list->length && taken.length == 1);
        } else {
            assert(!rt_new_unique_packed(s, &taken, LIST | I32));
            assert(!rt_push_unique_packed(s, &taken, 42, LIST | I32));
        }
        unsigned char *next = NULL;
        assert(!rt_unique_clone_native_text(s, &next, (const unsigned char *)"next", 4));
        exchange[0] = j;
        exchange[1] = (uintptr_t)next;
        exchange[2] = (uintptr_t)list;
        rt_move_unique_packed(list, &taken);
        rt_drop_unique_whole_text(text);
        *text = next;
        assert(!rt_leave_empty(s) && s->frame == root && s->stack == base);
    }
    Frame to;
    if (args[0]) {
        assert(rt_reserve_default(s, 321, &to) == PANIC);
        return PANIC;
    }
    assert(!rt_reserve_default(s, 320, &to));
    PackedList taken = {0};
    rt_move_unique_packed(&taken, list);
    assert(taken.length == 1 && !list->allocation);
    rt_drop_unique_packed(&taken);
    assert(!rt_leave_empty(s) && s->frame == root && s->stack == base);
    *dst = exchange[0];
    return OK;
}

static void native_collection_tail_limits(void) {
    State s = {.limit = MAX_HEAP};
    Frame root;
    uint64_t args[] = {0}, result = 0;
    unsigned layout = 4 | (1u << 16) | (1u << 24);
    assert(!rt_reserve_default(&s, 128, &root));
    root.stack_limit = 127 + native_owned_text_tail_bytes(4, 3);
    assert(rt_native_collection_outcome_tail_begin(&s, &result, args, native_collection_tail_frames,
                                                   NULL, NULL, layout) == PANIC);
    assert(s.problem == P_STACK && !s.heap && s.stack == 128);
    rt_catch(&s, NULL);
    root.stack_limit = 128 + native_owned_text_tail_bytes(4, 3) + 320;
    assert(!rt_native_collection_outcome_tail_begin(&s, &result, args, native_collection_tail_frames,
                                                    NULL, NULL, layout));
    assert(result == 99 && !s.heap && s.stack == 128 && s.frame == &root);
    args[0] = 1;
    assert(rt_native_collection_outcome_tail_begin(&s, &result, args, native_collection_tail_frames,
                                                   NULL, NULL, layout) == PANIC);
    assert(s.problem == P_STACK && !s.heap && s.stack == 128 && s.frame == &root);
    rt_catch(&s, NULL);
    assert(!rt_leave_empty(&s) && !s.stack && !s.heap && !s.frame);
    shutdown_heap(&s);
}

static void tail_limits(void) {
    State s = {.limit = MAX_HEAP};
    Frame root;
    Value result = {0};
    assert(!rt_reserve_default(&s, 128, &root));
    assert(rt_tail_begin(&s, NULL, NULL, switch_frames, 0) == PANIC && s.problem == P_STACK);
    rt_catch(&s, NULL);
    assert(rt_tail_begin(&s, NULL, NULL, switch_frames, UINT32_MAX) == PANIC && s.problem == P_STACK);
    rt_catch(&s, NULL);
    root.stack_limit = 127 + tail_bytes(4);
    assert(rt_tail_begin(&s, NULL, NULL, switch_frames, 4) == PANIC && s.problem == P_STACK);
    rt_catch(&s, NULL);
    root.stack_limit = 128 + tail_bytes(4) + 320;
    assert(!rt_tail_begin(&s, &result, NULL, switch_frames, 4));
    assert(s.frame == &root && s.stack == 128 && data(result)[0] == (uint8_t)4998);
    assert(!rt_leave(&s, &result, 1));
    assert(!s.stack && !s.heap && !s.frame);
    shutdown_heap(&s);
}

static void scalar_call_status(void) {
    State s = {.limit = MAX_HEAP, .stack_limit = 128};
    ScalarCallResult result = rt_stack_probe_scalar(&s, 128);
    assert(!result.bits && result.status == OK && !s.tag && !s.stack);
    result = rt_stack_probe_scalar(&s, 129);
    assert(!result.bits && result.status == PANIC && s.problem == P_STACK);
    rt_catch(&s, NULL);
    result = rt_fail_code_scalar(&s, P_OVERFLOW);
    assert(!result.bits && result.status == PANIC && s.problem == P_OVERFLOW);
    rt_catch(&s, NULL);
    assert(!s.tag && !s.heap);
}

static void frame_limits(void) {
    for (unsigned regional = 0; regional < 2; ++regional) {
        Region region = {.used = 30, .limit = 500};
        State s = {.limit = MAX_HEAP, .region = regional ? &region : NULL};
        size_t previous = *heap_limit(&s);
        Frame root, child, nested;
        Limits explicit = {.heap = 22, .stack = 256, .depth = 1, .depth_reason = E_DEEP};
        assert(!rt_reserve(&s, 64, &root, &explicit));
        assert(s.frame == &root && s.stack == 64 && available_heap(&s) == 22);
        assert(!rt_reserve_default(&s, 192, &child));
        assert(s.frame == &child && child.parent == &root && !child.limits && child.stack_limit == 256);
        assert(s.stack == 256 && available_heap(&s) == 22 && child.previous_heap == *heap_limit(&s));
        assert(rt_reserve_default(&s, 1, &nested) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(rt_reserve_default(&s, SIZE_MAX, &nested) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(rt_reserve(&s, 1, &nested, &explicit) == ERROR && s.problem == E_DEEP);
        rt_catch(&s, NULL);
        assert(rt_reserve(&s, 0, &nested, &explicit) == ERROR && s.problem == E_DEEP);
        rt_catch(&s, NULL);
        assert(s.frame == &child && s.stack == 256 && available_heap(&s) == 22);
        ++s.stack;
        assert(rt_reserve_default(&s, 1, &nested) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(rt_reserve(&s, 1, &nested, &explicit) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        --s.stack;
        assert(!rt_leave(&s, NULL, 0));
        assert(s.frame == &root && s.stack == 64 && available_heap(&s) == 22);
        assert(!rt_leave(&s, NULL, 0));
        assert(!s.frame && !s.stack && *heap_limit(&s) == previous);
        assert(s.limit == MAX_HEAP && region.limit == 500);
        assert(!rt_reserve_default(&s, MAX_STACK, &root));
        assert(rt_reserve_default(&s, 1, &child) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(!rt_leave(&s, NULL, 0));
        assert(!s.frame && !s.stack && *heap_limit(&s) == previous);
        s.stack_limit = 4096;
        assert(rt_reserve_default(&s, 4097, &root) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(!rt_reserve_default(&s, 4095, &root));
        assert(rt_reserve_default(&s, 2, &child) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(rt_reserve(&s, 2, &child, &explicit) == PANIC && s.problem == P_STACK);
        rt_catch(&s, NULL);
        assert(!rt_leave(&s, NULL, 0));
        assert(!s.frame && !s.stack && *heap_limit(&s) == previous);
    }
}

static uint64_t random_bits(void) {
    seed ^= seed >> 12;
    seed ^= seed << 25;
    seed ^= seed >> 27;
    return seed * UINT64_C(2685821657736338717);
}

static void stress(State *state) {
    enum { N = 5000 };
    Value live[N] = {0};
    size_t total = 0;
    for (size_t i = 0; i < 100000 + N; ++i) {
        unsigned index = i < N ? (unsigned)i : random_bits() % N;
        Value *entry = live + index;
        if (entry->owner) {
            assert((uintptr_t)entry->owner->data % ALLOCATION_ALIGNMENT == 0);
            assert(data(*entry) == entry->owner->data + TEXT_PREFIX);
            assert(managed_count(entry->owner) == (size_t)entry->length);
            assert(data(*entry)[0] == (unsigned char)index);
            assert(data(*entry)[entry->length - 1] == (unsigned char)(index + 1));
            assert(data(*entry)[entry->length] == 0);
            total -= allocated_bytes(entry->owner);
            replace(entry, (Value){0});
        }
        size_t bytes = 2 + random_bits() % (UINT64_C(1) << (random_bits() % 17));
        assert(allocate_value(state, entry, bytes, false) == OK);
        assert(payload_bytes(entry->owner) > bytes + TEXT_PREFIX);
        assert(entry->owner->references == 1);
        entry->length = (int64_t)bytes;
        data(*entry)[0] = (unsigned char)index;
        data(*entry)[bytes - 1] = (unsigned char)(index + 1);
        total += allocated_bytes(entry->owner);
        assert(state->heap == total);
    }
    assert(state->mapped > SEGMENT_SIZE);
    for (int i = N - 1; i >= 0; --i) release(live[i]);
    assert(!state->heap);
}

static void refusal(State *s) {
    Value original = {0};
    assert(!allocate_value(s, &original, 10, false));
    Value snapshot = original;
    size_t live = s->heap;
    s->limit = live + block_bytes(2) - 1;
    assert(allocate_value(s, &original, 1, false) == ERROR);
    assert(s->heap == live && s->tag == ERROR);
    assert(s->problem == E_MEMORY && !s->reason.address);
    assert(original.owner == snapshot.owner);
    assert(original.bits == snapshot.bits);
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;
    assert(allocate_value(s, &original, SIZE_MAX, false) == ERROR);
    assert(acquire(s, SIZE_MAX) == NULL);
    rt_catch(s, NULL);
    release(original);
    assert(!s->heap);
}

static void pool_churn(State *s) {
    enum { COUNT = 911, CAPACITY = 65536 + 1024 + 32 };
    Allocation *blocks[COUNT] = {0};
    Duty node = {0};
    assert(!rt_enter_region(s, &node, CAPACITY, SCOPE_POOL));
    size_t total = 0, physical = s->heap;
    assert(physical > CAPACITY);
    for (unsigned j = 0; j < 100000; ++j) {
        unsigned index = (unsigned)(random_bits() % COUNT);
        Allocation *p = blocks[index];
        if (p) {
            assert(p->data[0] == (unsigned char)index);
            assert(p->data[payload_bytes(p) - 1] == (unsigned char)(index + 1));
            total -= allocated_bytes(p);
            reclaim(p);
        }
        size_t size = 1 + (random_bits() % (1u << (random_bits() % 12)));
        blocks[index] = p = acquire(s, size);
        if (p) {
            assert((p->extent & SCOPED_ALLOCATION) && !direct_block(p));
            assert(payload_bytes(p) >= size);
            assert(!((uintptr_t)p->data % ALLOCATION_ALIGNMENT));
            p->data[0] = (unsigned char)index;
            p->data[payload_bytes(p) - 1] = (unsigned char)(index + 1);
            total += allocated_bytes(p);
        }
        assert(s->heap == physical && s->region->used == total && total <= CAPACITY);
    }
    for (unsigned j = 0; j < COUNT; ++j) if (blocks[j]) reclaim(blocks[j]);
    assert(!s->region->used);
    Allocation *whole = acquire(s, 65536 - ALLOCATION_ALIGNMENT);
    Allocation *tail = acquire(s, 1024 - ALLOCATION_ALIGNMENT);
    Allocation *last = acquire(s, 1);
    assert(whole && tail && last && !acquire(s, 1));
    assert(!direct_block(whole) && !grow_direct(s, whole, 131072));
    reclaim(tail);
    reclaim(last);
    reclaim(whole);
    assert(!s->region->used);
    rt_exit_scope(s, &node);
    assert(!s->region && !s->heap && !s->frame->duties);
}

static void arena_lifetime(State *s) {
    Duty node = {0}, inner = {0};
    assert(!rt_enter_region(s, &node, 0, SCOPE_ARENA));
    Region *outer = s->region;
    Value root = {0}, text = {0}, strings = {0};
    assert(!allocate_value(s, &root, 7, 0));
    size_t total = s->heap;
    for (int i = 0; i < 10000; ++i) {
        size_t used = outer->used;
        size_t count = random_bits() % 900;
        Allocation *p = acquire(s, count);
        assert(p && !((uintptr_t)p->data % ALLOCATION_ALIGNMENT));
        assert(payload_bytes(p) >= count && outer->used >= used + allocated_bytes(p));
        memset(p->data, 3, count);
        reclaim(p);
    }
    assert(s->heap > total);
    assert(!rt_enter_region(s, &inner, 1 << 18, SCOPE_POOL));
    assert(!duplicate(s, &text, literal("alive"), 1, 0));
    for (int k = 0; k < 1400; ++k) assert(!rt_append(s, &strings, &text, NULL, LIST | STR));
    assert(text.owner->references == 1401);
    assert(!((uintptr_t)data(strings) % ALLOCATION_ALIGNMENT));
    release(text);
    rt_exit_scope(s, &inner);
    assert(s->region == outer);
    rt_exit_scope(s, &node);
    assert(!s->region && s->heap && !s->frame->duties);
    release(root);
    assert(!compare_value(STR, *item(strings, 1399), literal("alive")));
    release(strings);
    assert(!s->heap);
}

static void unique_region_storage(State *s) {
    Duty outer = {0}, inner = {0};
    assert(!rt_enter_region(s, &outer, 65536, SCOPE_POOL));
    allocation_of_payload(s->region)->references = UINT32_C(0x8000002a);
    for (unsigned j = 0; j < 1024; ++j) {
        Allocation *a = acquire_unique(s, 27), *b = acquire_unique(s, 27);
        assert(a && b);
        a->references = UINT32_C(0x8000002a);
        b->references = 0;
        memset(b->data, 0x5a, 27);
        reclaim_unique(a);
        Allocation *c = acquire_unique(s, 27);
        assert(c && c != b);
        c->references = UINT32_C(0x8000002a);
        for (unsigned k = 0; k < 27; ++k) assert(b->data[k] == 0x5a);
        reclaim_unique(c);
        reclaim_unique(b);
        assert(!s->region->used);
    }
    assert(!rt_enter_region(s, &inner, 0, SCOPE_ARENA));
    allocation_of_payload(s->region)->references = UINT32_C(0x8000002a);
    Allocation *a = acquire_unique(s, 6000);
    assert(a);
    a->references = UINT32_C(0x8000002a);
    reclaim_unique(a);
    rt_exit_scope(s, &inner);
    assert(!s->region->used);
    rt_exit_scope(s, &outer);
    assert(!s->region && !s->heap && !s->frame->duties);
}

static void regions(State *s) {
    Frame frame = {0};
    s->frame = &frame;
    pool_churn(s);
    arena_lifetime(s);
    unique_region_storage(s);
    Duty node = {0};
    uint64_t cap = SIZE_MAX;
    assert(rt_enter_region(s, &node, cap, SCOPE_POOL) == ERROR);
    assert(!s->region && !s->heap && !frame.duties);
    rt_catch(s, NULL);
    s->limit = 256;
    cap = 512;
    assert(rt_enter_region(s, &node, cap, SCOPE_POOL) == ERROR);
    assert(!s->region && !s->heap && !frame.duties);
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;
    s->frame = NULL;
}

static int allowed_key(State *s, Value *dst, Value *args) {
    (void)s;
    *dst = number(args[0].bits == 7);
    return OK;
}

static int positive_key(State *s, Value *dst, Value *args) {
    (void)s;
    *dst = number((int32_t)args[0].bits > 0);
    return OK;
}

static int first_order(State *s, Value *dst, Value *args) {
    (void)s;
    *dst = number(args[0].bits == 17);
    return OK;
}

static void database_regions(State *s) {
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    Value shop = {0}, tx = {0}, local = {0}, result = {0};
    Value key = number(7), original = number(11), next = number(16);
    assert(!rt_db_new(s, &shop));
    assert(!rt_db_write(s, &key, &shop, &original, 1));
    assert(!rt_db_begin(s, &tx, &shop));
    assert(!rt_db_write(s, &key, &tx, &next, 1));
    Duty node = {0};
    assert(!rt_enter_region(s, &node, 4096, SCOPE_POOL));
    assert(!rt_db_read(s, &result, &shop, &key, 1) && result.bits == 11);
    assert(rt_db_write(s, &key, &shop, &next, 1) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(rt_db_begin(s, &local, &shop) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(rt_db_commit(s, NULL, &tx) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(!rt_db_new(s, &local));
    assert(!rt_db_write(s, &key, &local, &next, 1));
    assert(!rt_db_read(s, &result, &local, &key, 1) && result.bits == 16);
    release(local);
    rt_exit_scope(s, &node);
    assert(!rt_db_commit(s, NULL, &tx));
    Value reader = {0}, filtered = {0}, combined = {0}, invalid = {0};
    rt_db_only(s, &reader, &shop);
    s->limit = s->heap;
    assert(!rt_db_restrict(s, &filtered, &reader, allowed_key, 128));
    assert(!rt_db_read(s, &result, &filtered, &key, 1) && result.bits == 16);
    assert(rt_db_restrict(s, &filtered, &filtered, positive_key, 256) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(!rt_db_read(s, &result, &filtered, &key, 1) && result.bits == 16);
    s->limit = MAX_HEAP;
    assert(!rt_db_restrict(s, &combined, &filtered, positive_key, 256));
    for (unsigned j = 0; j < 1024; ++j)
        assert(!rt_db_restrict(s, &combined, &combined, positive_key, 128));
    assert(!rt_db_read(s, &result, &combined, &key, 1) && result.bits == 16);
    Value other = number(8);
    assert(rt_db_read(s, &result, &combined, &other, 1) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    frame.stack_limit = 255;
    assert(rt_db_read(s, &result, &combined, &key, 1) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    frame.stack_limit = MAX_STACK;
    assert(!rt_db_restrict(s, &invalid, &combined, first_order, 128));
    assert(rt_db_read(s, &result, &invalid, &key, 1) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(rt_db_restrict(s, &invalid, &tx, allowed_key, 128) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    rt_db_only(s, &invalid, &tx);
    assert(rt_db_write(s, &key, &invalid, &original, 1) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    release(invalid);
    release(combined);
    release(filtered);
    release(reader);
    release(tx);
    release(shop);
    assert(!s->heap && !s->region && !frame.duties);
    s->frame = NULL;
}

static int can_view(State *s, Value *dst, Value *args) {
    (void)s;
    bool own = args[0].bits == args[5].bits;
    bool admin = args[2].bits != 0;
    *dst = number(own || admin);
    return OK;
}

static void denied(State *s, Value *cap, Reason reason) {
    Value row[4] = {number(71), number(72), number(73), number(74)};
    assert(rt_db_open(s, row, cap, NULL, 4) == ERROR && s->problem == (unsigned)reason);
    for (unsigned j = 0; j < 4; ++j) assert(row[j].bits == 71 + j);
    rt_catch(s, NULL);
}

static void protected_source(State *s) {
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    Value shop = {0}, orders = {0}, other = {0}, data[4] = {0};
    Value a = number(17), b = number(18), absent = number(19);
    Value first[4] = {a, number(3), number(7), number(222)};
    Value second[4] = {b, number(3), number(7), number(333)};
    assert(!rt_db_new(s, &shop) && !rt_db_new(s, &other));
    assert(!rt_db_write(s, &a, &shop, first, 4));
    assert(!rt_db_write(s, &b, &shop, second, 4));
    unsigned layout = db_layout(4, 0, 2, 1, 3);
    assert(!rt_db_protect(s, &orders, &shop, can_view, layout, 256));
    assert(rt_db_read(s, data, &shop, &a, 4) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(rt_db_write(s, &a, &shop, second, 4) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    assert(rt_db_protect(s, &orders, &shop, can_view, layout, 256) == ERROR && s->problem == E_DENIED);
    rt_catch(s, NULL);
    Value one = {0}, two = {0}, missing = {0}, narrowed = {0};
    rt_db_cap(s, &one, &orders, &a);
    denied(s, &one, E_DENIED);
    Value alice[3] = {number(7), number(3), number(0)};
    Value bob[3] = {number(8), number(3), number(0)};
    Request request = {shop.owner, alice, 3, 111, 3, false};
    s->request = &request;
    denied(s, &one, E_DENIED);
    rt_db_cap(s, &one, &orders, &a);
    rt_db_cap(s, &two, &orders, &b);
    rt_db_cap(s, &missing, &orders, &absent);
    assert(!rt_db_open(s, data, &one, NULL, 4) && data[3].bits == 222);
    assert(!rt_db_open(s, data, &two, NULL, 4) && data[3].bits == 333);
    denied(s, &missing, E_DENIED);
    Duty guard = {0}, nested = {0};
    Value meta = {0}, info = {0};
    Value reader = {0};
    rt_db_only(s, &reader, &shop);
    assert(!rt_db_restrict(s, &reader, &reader, positive_key, 128));
    assert(!rt_db_restrict(s, &reader, &reader, first_order, 128));
    rt_db_cap(s, &narrowed, &reader, &a);
    assert(!rt_db_open(s, data, &narrowed, NULL, 4) && data[3].bits == 222);
    rt_db_cap(s, &narrowed, &reader, &b);
    denied(s, &narrowed, E_DENIED);
    assert(!rt_authority(s, &guard, &reader, &meta));
    release(reader);
    assert(!rt_db_open(s, data, &one, NULL, 4));
    denied(s, &two, E_DENIED);
    rt_exit_scope(s, &guard);
    assert(!rt_authority(s, &guard, &one, &meta));
    assert(!rt_db_open(s, data, &one, NULL, 4));
    denied(s, &two, E_DENIED);
    assert(!rt_authority(s, &nested, &shop, &info));
    rt_db_cap(s, &narrowed, &shop, &b);
    denied(s, &narrowed, E_DENIED);
    denied(s, &two, E_DENIED);
    rt_exit_scope(s, &nested);
    rt_exit_scope(s, &guard);
    denied(s, &narrowed, E_DENIED);
    assert(!rt_db_open(s, data, &two, NULL, 4));
    request.revoked = true;
    denied(s, &one, E_REVOKED);
    request = (Request){shop.owner, bob, 3, 112, 3, false};
    denied(s, &one, E_DENIED);
    rt_db_cap(s, &one, &orders, &a);
    denied(s, &one, E_DENIED);
    request.grant = 113;
    bob[2] = number(1);
    denied(s, &one, E_DENIED);
    rt_db_cap(s, &one, &orders, &a);
    assert(!rt_db_open(s, data, &one, NULL, 4) && data[3].bits == 222);
    request = (Request){shop.owner, bob, 3, 114, 4, false};
    rt_db_cap(s, &one, &orders, &a);
    denied(s, &one, E_DENIED);
    request.source = other.owner;
    denied(s, &one, E_DENIED);
    s->request = NULL;
    release(narrowed);
    release(missing);
    release(one);
    release(two);
    release(orders);
    release(shop);
    release(other);
    assert(!s->heap && !s->authority && !frame.duties);
    s->frame = NULL;
}

static void diagnostic_payload(State *s) {
    Value text = {0};
    assert(failure(s, E_INTEGER) == ERROR);
    assert(s->problem == E_INTEGER && !s->reason.address && !reason_payload_owner(&s->reason) && !reason_payload_value(&s->reason).length);
    rt_catch(s, &text);
    assert(text.length == 14 && !memcmp(data(text), "InvalidInteger", 14));
    release(text);
    text = (Value){0};
    assert(!allocate_value(s, &text, 4, STR));
    memcpy(data(text), "oops", 4);
    text.length = 4;
    assert(rt_fail(s, NULL, &text, NULL, E_CUSTOM) == ERROR);
    release(text);
    assert(reason_payload_owner(&s->reason));
    assert(rt_fail_code(s, E_READ) == ERROR);
    assert(s->problem == E_READ && !s->reason.address && !reason_payload_owner(&s->reason) && !s->heap);
    text = (Value){0};
    rt_catch(s, &text);
    assert(text.length == 10 && !memcmp(data(text), "ReadFailed", 10));
    release(text);
    text = (Value){0};
    assert(allocate_value(s, &text, 4, STR) == OK);
    memcpy(data(text), "oops", 4);
    text.length = 4;
    assert(rt_fail(s, NULL, &text, NULL, P_CUSTOM) == PANIC);
    release(text);
    assert(reason_payload_owner(&s->reason) && s->heap);
    rt_catch_discard(s);
    assert(!s->tag && s->problem == R_OK && !reason_payload_owner(&s->reason) && !s->heap);
    assert(rt_fail_code(s, E_INTEGER) == ERROR);
    rt_catch_discard(s);
    assert(!s->tag && s->problem == R_OK && !reason_payload_owner(&s->reason) && !s->heap);
    unsigned char *header = NULL, *alias = NULL;
    assert(reserve_whole_text(s, &header, 4, 4));
    size_t length = 4;
    memcpy(header, &length, TEXT_PREFIX);
    memcpy(whole_text_chars(header), "oops", length + 1);
    Allocation *owner = whole_text_owner(header);
    rt_copy_whole_text(&alias, &header);
    assert(reference_count(owner) == 2);
    assert(rt_fail_owned_header(s, header, E_CUSTOM) == ERROR);
    assert(reference_count(owner) == 3 && reason_payload_owner(&s->reason) == owner && reason_payload_value(&s->reason).length == 4);
    Value header_view = rt_reason_view_header(E_CUSTOM, &s->reason);
    assert(header_view.owner == owner && header_view.length == 4 && !memcmp(data(header_view), "oops", 4));
    ReasonPayload duplicate = s->reason;
    retain_reference(reason_payload_owner(&duplicate));
    rt_release_reason_header(&duplicate);
    assert(reference_count(owner) == 3);
    assert(rt_fail_owned_header(s, header, P_CUSTOM) == PANIC);
    assert(reference_count(owner) == 3);
    rt_drop_whole_text(&header);
    rt_drop_whole_text(&alias);
    assert(reference_count(owner) == 1 && s->heap);
    text = (Value){0};
    rt_catch(s, &text);
    assert(text.owner == owner && text.length == 4 && !memcmp(data(text), "oops", 4));
    assert(reference_count(owner) == 1 && !reason_payload_owner(&s->reason));
    release(text);
    text = (Value){0};
    assert(!s->heap);
    assert(reserve_whole_text(s, &header, 0, 0));
    assert(rt_fail_owned_header(s, header, P_CUSTOM) == PANIC && reason_payload_value(&s->reason).length == 0);
    rt_drop_whole_text(&header);
    rt_catch_discard(s);
    assert(!s->heap && !reason_payload_owner(&s->reason) && !s->tag);
    // Legacy diagnostics must not admit a removed strided-view layout.
    assert(allocate_value(s, &text, 7, STR) == OK);
    memcpy(data(text), "abcdefg", 7);
    text.length = 4;
    text.stride = -2;
    text.bits += 6;
    assert(rt_fail(s, NULL, &text, NULL, E_CUSTOM) == ERROR);
    assert(s->problem == E_DENIED && !reason_payload_owner(&s->reason));
    release(text);
    text = (Value){0};
    rt_catch_discard(s);
    assert(!s->heap);
    // Moving a whole local header is a single ownership transfer.
    assert(reserve_whole_text(s, &header, 4, 4));
    memcpy(header, &length, TEXT_PREFIX);
    memcpy(whole_text_chars(header), "oops", length + 1);
    owner = whole_text_owner(header);
    assert(reference_count(owner) == 1);
    assert(rt_fail_move_header(s, &header, E_CUSTOM) == ERROR);
    assert(!header && reason_payload_owner(&s->reason) == owner && reference_count(owner) == 1);
    rt_catch(s, &text);
    assert(text.owner == owner && text.length == 4 && !memcmp(data(text), "oops", 4));
    release(text);
    text = (Value){0};
    assert(!s->heap);
    static const struct { size_t length; unsigned char text[7]; } static_reason = {6,"custom"};
    BorrowedSpan static_caught={0};
    assert(rt_fail_static_header(s,(const unsigned char *)&static_reason,E_CUSTOM)==ERROR);
    s->secondary.reason=reason_header_payload((const unsigned char *)&static_reason,false);
    s->secondary.problem=P_CUSTOM;
    s->secondary.tag=PANIC;
    rt_catch_static_header_span(s,&static_caught);
    assert(static_caught.data==static_reason.text && static_caught.length==6);
    assert(!s->tag && !s->heap && !s->reason.address && !s->secondary.reason.address);
    assert(rt_fail_static_header(s,NULL,P_CUSTOM)==PANIC);
    rt_catch_static_header_span(s,&static_caught);
    assert(!static_caught.data && !static_caught.length && !s->tag && !s->heap);
    const unsigned char *whole_reason = NULL;
    assert(rt_fail_static_header(s,(const unsigned char *)&static_reason,E_CUSTOM)==ERROR);
    rt_catch_native_static_header(s,&whole_reason);
    assert(whole_reason==(const unsigned char *)&static_reason);
    assert(!s->tag && !s->heap && !s->reason.address);
    // The code-only link variants preserve every builtin reason and never
    // allocate a diagnostic payload. Whole-program linking admits them only
    // when no custom reason producer is reachable.
    for (Reason code = P_OVERFLOW; code < R_COUNT; ++code) {
        assert(reason_name_length(code)==strlen(reason_name(code)));
        if (code == P_CUSTOM || code == E_CUSTOM) continue;
        int status = rt_fail_code(s, code);
        Value original = reason_view(code, &s->reason);
        rt_catch_discard(s);
        assert(rt_fail_code_only(s, code) == status && s->problem == (unsigned)code);
        Value specialized = rt_reason_view_code(code, &s->reason);
        assert(original.length == specialized.length && !original.owner && !specialized.owner);
        if (original.length) assert(!memcmp(data(original), data(specialized), (size_t)original.length));
        rt_release_reason_code(&s->reason);
        rt_catch_discard(s);
        assert(!s->tag && !s->heap && !s->reason.address);
        assert(rt_fail_code_only(s,code)==status);
        s->secondary.tag=(unsigned)status;
        s->secondary.problem=(unsigned)code;
        BorrowedSpan caught={0};
        rt_catch_code_span(s,&caught);
        assert(caught.length==(size_t)original.length);
        assert(caught.data == data(original) || !memcmp(caught.data,data(original),caught.length));
        assert(!s->tag && !s->problem && !s->heap && !s->reason.address && !s->secondary.tag && !s->secondary.reason.address);
        assert(rt_fail_code_only(s,code)==status);
        const unsigned char *whole = NULL;
        rt_catch_native_static_header(s,&whole);
        assert(whole_text_length(whole)==caught.length);
        assert(!memcmp(whole + TEXT_PREFIX,caught.data,caught.length));
        assert(!s->tag && !s->heap && !s->reason.address);

        assert(rt_fail_code_only(s,code)==status);
        rt_catch_static_header_span(s,&caught);
        assert(caught.length==(size_t)original.length);
        assert(caught.data==data(original) || !memcmp(caught.data,data(original),caught.length));
        assert(!s->tag && !s->heap && !s->reason.address);
    }
}

static void restricted_input(State *s) {
    Request request = {0};
    s->request = &request;
    unsigned char storage[INPUT_BYTES];
    s->input = storage;
    __builtin_memcpy(s->input, "ab\r\noversized\nz\n", 16);
    s->begin = 0;
    s->end = 16;
    Value text = number(53);
    assert(rt_input(s, &text, NULL, NULL, 2) == ERROR && s->problem == E_DENIED);
    assert(!s->begin && text.bits == 53 && !s->heap);
    rt_catch(s, NULL);
    request.revoked = true;
    assert(rt_input(s, &text, NULL, NULL, 2) == ERROR && s->problem == E_REVOKED);
    assert(!s->begin && text.bits == 53 && !s->heap);
    rt_catch(s, NULL);
    s->request = NULL;
    assert(!rt_input(s, &text, NULL, NULL, 2) && text.length == 2 && s->begin == 4);
    assert(!memcmp(data(text), "ab", 3));
    Allocation *previous = text.owner;
    assert(rt_input(s, &text, NULL, NULL, 2) == ERROR && s->problem == E_LONG);
    assert(text.owner == previous && !memcmp(data(text), "ab", 3) && s->begin == 14);
    rt_catch(s, NULL);
    assert(!rt_input(s, &text, NULL, NULL, 1) && text.length == 1 && s->begin == s->end);
    assert(!memcmp(data(text), "z", 2) && !s->discard_input);
    release(text);
    s->input = NULL;
    text = number(53);
    assert(rt_input(s, &text, NULL, NULL, 1) == ERROR && s->problem == E_READ && text.bits == 53);
    rt_catch(s, NULL);
    assert(!s->heap);
}


static void integer_input(State *s) {
    unsigned char storage[INPUT_BYTES] = "-128\r\n12345\n+7\nnext\n\n";
    s->input = storage;
    s->begin = 0;
    s->end = strlen((char *)storage);
    Request request = {0};
    s->request = &request;
    ScalarNumber result = rt_input_int(s, (4u << 8) | I8);
    assert(result.reason == E_DENIED && s->problem == E_DENIED);
    assert(!result.bits && !s->begin && !s->heap);
    rt_catch(s, NULL);
    request.revoked = true;
    result = rt_input_int(s, (4u << 8) | I8);
    assert(result.reason == E_REVOKED && s->problem == E_REVOKED);
    assert(!result.bits && !s->begin && !s->heap);
    rt_catch(s, NULL);
    s->request = NULL;
    result = rt_input_int(s, (4u << 8) | I8);
    assert(result.reason == R_OK && result.bits == (uint64_t)-128 && !s->heap);
    result = rt_input_int(s, (4u << 8) | I8);
    assert(result.reason == E_LONG && s->problem == E_LONG && !result.bits && !s->heap);
    rt_catch(s, NULL);
    result = rt_input_int(s, (2u << 8) | U8);
    assert(result.reason == R_OK && result.bits == 7 && !s->heap);
    Value text = {0};
    assert(rt_input(s, &text, NULL, NULL, 4) == OK);
    assert(text.length == 4 && !memcmp(data(text), "next", 4));
    release(text);
    result = rt_input_int(s, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !result.bits && !s->heap);
    rt_catch(s, NULL);
    s->input = NULL;
    result = rt_input_int(s, I32);
    assert(result.reason == E_READ && s->problem == E_READ && !result.bits && !s->heap);
    rt_catch(s, NULL);
    const unsigned char digits[] = "x27";
    result = rt_parse_int(s, digits + 1, 2, I32);
    assert(result.reason == R_OK && result.bits == 27 && !s->heap);
    result = rt_parse_int(s, digits, 3, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !s->heap);
    rt_catch(s, NULL);
    result = rt_unit_parse_spans(s, (const unsigned char *)"9kg", 3,
                                (const unsigned char *)"kg", 2, I32);
    assert(result.reason == R_OK && result.bits == 9 && !s->heap);
    result = rt_unit_parse_spans(s, (const unsigned char *)"9kg", 3,
                                (const unsigned char *)"ms", 2, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !s->heap);
    rt_catch(s, NULL);
    struct { size_t length; unsigned char chars[4]; } whole_quantity = {3, {'9','k','g',0}},
                                                       whole_suffix = {2, {'k','g',0,0}};
    unsigned char *header = (unsigned char *)&whole_quantity, *ending = (unsigned char *)&whole_suffix;
    result = rt_unit_parse_whole(s, header, ending, I32);
    assert(result.reason == R_OK && result.bits == 9 && !s->heap);
    const unsigned char window_quantity[] = {'x','9','k','g','x'};
    result = rt_unit_parse_native(s, window_quantity + 1, 3, ending, I32);
    assert(result.reason == R_OK && result.bits == 9 && !s->heap);
    result = rt_unit_parse_native(s, window_quantity + 1, 2, ending, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !result.bits && !s->heap);
    rt_catch(s, NULL);
    result = rt_unit_parse_native(s, NULL, 0, ending, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !result.bits && !s->heap);
    rt_catch(s, NULL);
    result = rt_unit_parse_whole(s, header, ending, I8);
    assert(result.reason == R_OK && result.bits == 9 && !s->heap);
    whole_quantity.chars[2] = 's';
    result = rt_unit_parse_whole(s, header, ending, I32);
    assert(result.reason == E_INTEGER && s->problem == E_INTEGER && !result.bits && !s->heap);
    rt_catch(s, NULL);
    result = rt_unit_scale_integer(s, (uint64_t)-1500, 1, 1000, I64 | (UNIT_FLOOR << 8));
    assert(result.reason == R_OK && result.bits == (uint64_t)-2 && !s->heap);
    result = rt_unit_scale_integer(s, 2500, 1, 1000, I64 | (UNIT_ROUND << 8));
    assert(result.reason == R_OK && result.bits == 2 && !s->heap);
    result = rt_unit_scale_integer(s, 127, 2, 1, I8);
    assert(result.reason == P_OVERFLOW && s->problem == P_OVERFLOW && !s->heap);
    rt_catch(s, NULL);
    result = rt_unit_scale_real(s, bits_real(-2500.0), 1, 1000, F64 | (UNIT_ROUND << 8));
    assert(result.reason == R_OK && real_bits(result.bits) == -2.0 && !s->heap);
    result = rt_unit_scale_real(s, bits_real(-0.0), 1, 1000, F32 | (UNIT_FLOOR << 8));
    assert(result.reason == R_OK && result.bits == bits_real(-0.0) && !s->heap);
    result = rt_pow_mod_native(s, 2, 10, 17, I32);
    assert(result.reason == R_OK && result.bits == 4 && !s->heap);
    result = rt_pow_mod_native(s, 2, (uint64_t)-1, 17, I32);
    assert(result.reason == R_ABSENT && !result.bits && s->problem == R_ABSENT && !s->heap);
    rt_catch(s, NULL);
    result = rt_pow_mod_native(s, 2, 3, 0, I32);
    assert(result.reason == P_ZERO && !result.bits && s->problem == P_ZERO && !s->heap);
    rt_catch(s, NULL);
    assert(rt_fma_native(s, bits_real(1.5), bits_real(2.0), bits_real(0.25), F64) == bits_real(3.25));
    assert(!s->heap);
    uint64_t available = rt_available_native(s);
    assert(available >= 1 && available <= THREAD_CORES && !s->heap);
    result = rt_random_native(s);
    if (result.reason == R_OK)
        assert(result.bits == (uint64_t)(int64_t)(int32_t)result.bits);
    else {
        assert(result.reason == E_RANDOM && s->problem == E_RANDOM);
        rt_catch(s, NULL);
    }
    result = rt_time_native(s, 0, HOST_MONOTONIC);
    assert(result.reason == R_OK && result.bits <= INT64_MAX && !s->heap);
    result = rt_time_native(s, 0, HOST_SLEEP);
    assert(result.reason == R_OK && !result.bits && !s->heap);
    result = rt_time_native(s, UINT64_MAX, HOST_SLEEP);
    assert(result.reason == P_OVERFLOW && s->problem == P_OVERFLOW && !s->heap);
    rt_catch(s, NULL);
}

static void whole_input(State *s) {
    unsigned char storage[INPUT_BYTES] = "abc\n123456\n\n42";
    s->input = storage;
    s->begin = 0;
    s->end = strlen((char *)storage);
    unsigned char *line = NULL;
    assert(rt_input_whole(s, &line, 8) == OK);
    assert(line && whole_text_length(line) == 3 && !memcmp(whole_text_chars(line), "abc", 4));
    unsigned char *saved = line;
    size_t charged = s->heap;
    assert(rt_input_whole(s, &line, 3) == ERROR && s->problem == E_LONG);
    assert(line == saved && whole_text_length(line) == 3 && s->heap == charged);
    rt_catch(s, NULL);
    assert(rt_input_whole(s, &line, 0) == OK && !line && !s->heap);
    assert(rt_input_whole(s, &line, 8) == OK);
    ScalarNumber number = rt_parse_whole_int(s, line, I32);
    assert(number.reason == R_OK && number.bits == 42);
    rt_drop_whole_text(&line);
    assert(!line && !s->heap);
    s->input = NULL;
    assert(rt_input_whole(s, &line, 8) == ERROR && s->problem == E_READ && !line);
    rt_catch(s, NULL);
    unsigned char pressure[INPUT_BYTES] = "\nabc\n";
    s->input = pressure;
    s->begin = 0;
    s->end = strlen((char *)pressure);
    size_t previous = s->limit;
    s->limit = 0;
    assert(rt_input_whole(s, &line, 8) == OK && !line);
    assert(rt_input_whole(s, &line, 8) == ERROR && s->problem == E_MEMORY && !line && !s->heap);
    rt_catch(s, NULL);
    s->limit = previous;
    s->input = NULL;
    assert(!s->heap);
    struct { Value generic[2]; unsigned char *whole[2]; } slots = {0};
    assert((size_t)((unsigned char *)&slots.whole[0] - (unsigned char *)&slots) == whole_slot_offset(2, 0));
    assert((size_t)((unsigned char *)&slots.whole[1] - (unsigned char *)&slots) == whole_slot_offset(2, 1));
    assert(sizeof(slots) == whole_slot_offset(2, 2) && frame_zero_words(2, 2) * 8 == sizeof(slots));
    for (size_t full = 1; full < MAX_STACK / SLOT_SIZE; full *= 2) {
        for (size_t whole = 0; whole < MAX_STACK / SLOT_SIZE - full; whole += 127) {
            assert(whole_slot_offset(full, whole) <= (full + whole) * SLOT_SIZE);
            assert(frame_zero_words(full, whole) * 8 == whole_slot_offset(full, whole));
        }
    }
    Frame frame;
    assert(rt_reserve_default(s, sizeof(slots) + sizeof(frame), &frame) == OK);
    assert(reserve_whole_text(s, &slots.whole[0], 17, 17));
    assert(reserve_whole_text(s, &slots.whole[1], 65, 65));
    assert(rt_leave_whole_plain(s, slots.generic, 2, 2) == OK && !s->heap && !s->stack);
    Frame parent, child;
    unsigned char *owned[2] = {0};
    size_t limit = *heap_limit(s);
    assert(whole_slot_offset(0, 0) == 0 && frame_zero_words(0, 0) == 0);
    assert(whole_slot_offset(0, 2) == sizeof(owned) && frame_zero_words(0, 2) == 2);
    assert(rt_reserve_default(s, sizeof(parent), &parent) == OK);
    Limits restricted = {.heap = 128, .stack = MAX_STACK, .depth = UINT32_MAX};
    assert(rt_reserve(s, sizeof(child) + sizeof(owned), &child, &restricted) == OK);
    assert(reserve_whole_text(s, &owned[0], 17, 17));
    assert(reserve_whole_text(s, &owned[1], 33, 33));
    assert(failure(s, E_BAD_VALUE) == ERROR);
    assert(rt_leave_owned(s, owned, 2) == ERROR && !s->heap && s->frame == &parent);
    assert(s->problem == E_BAD_VALUE && s->stack == sizeof(parent) && *heap_limit(s) == limit);
    rt_catch(s, NULL);
    assert(rt_leave_empty(s) == OK && !s->stack && !s->frame);
    unsigned char *original = NULL, *alias = NULL, *moved = NULL;
    assert(reserve_whole_text(s, &original, 17, 17));
    Allocation *owner = whole_text_owner(original);
    assert(reference_count(owner) == 1);
    rt_copy_whole_text(&alias, &original);
    assert(alias == original && reference_count(owner) == 2);
    rt_copy_whole_text(&alias, &original);
    rt_copy_whole_text(&alias, &alias);
    assert(reference_count(owner) == 2);
    rt_move_whole_text(&moved, &original);
    assert(!original && moved == alias && reference_count(owner) == 2);
    rt_move_whole_text(&moved, &moved);
    assert(reference_count(owner) == 2);
    rt_move_whole_text(&alias, &moved);
    assert(!moved && reference_count(owner) == 1);
    rt_drop_whole_text(&alias);
    assert(!alias && !s->heap);
    rt_copy_whole_text(&alias, &original);
    assert(!alias && !s->heap);
    struct { unsigned char *owned[1]; const unsigned char *static_text[2]; } mixed = {0};
    const struct { size_t length; unsigned char bytes[1]; } literal = {1, {'x'}};
    mixed.static_text[0] = mixed.static_text[1] = (const unsigned char *)&literal;
    assert((size_t)((unsigned char *)&mixed.static_text[0] - (unsigned char *)&mixed) == whole_slot_offset(0, 1));
    assert(sizeof(mixed) == whole_slot_offset(0, 3));
    assert(frame_zero_words(0, 3) == 3);
    assert(rt_reserve_default(s, sizeof(mixed) + sizeof(child), &child) == OK);
    assert(reserve_whole_text(s, &mixed.owned[0], 17, 17));
    assert(rt_leave_owned(s, mixed.owned, 1) == OK && !s->heap && !s->stack);
    assert(mixed.static_text[0] == mixed.static_text[1] && whole_text_length(mixed.static_text[0]) == 1);
}

static void whole_text_comparisons(State *s) {
    struct { size_t length; unsigned char bytes[3]; } a = {3, {'a', 0, 'b'}}, b = {3, {'a', 0, 'c'}};
    struct { size_t length; unsigned char bytes[4]; } c = {4, {'a', 0, 'b', 0}};
    unsigned char *first = (unsigned char *)&a, *second = (unsigned char *)&b, *longer = (unsigned char *)&c;
    assert(rt_compare_whole(s, NULL, NULL, EQ << 8));
    assert(rt_compare_whole(s, NULL, first, LT << 8));
    assert(rt_compare_whole(s, first, NULL, GT << 8));
    assert(rt_compare_whole(s, first, first, EQ << 8));
    assert(rt_compare_whole(s, first, second, LT << 8));
    assert(rt_compare_whole(s, second, first, GT << 8));
    assert(rt_compare_whole(s, first, longer, LE << 8));
    assert(!rt_compare_whole(s, first, longer, EQ << 8));
    assert(rt_compare_whole_auto(s, first, second, NE << 8));
    assert(rt_affix_whole(s, first, NULL, STARTS));
    assert(rt_affix_whole(s, NULL, NULL, ENDS));
    assert(!rt_affix_whole(s, NULL, first, ENDS));
    assert(rt_affix_whole(s, longer, first, STARTS));
    assert(!rt_affix_whole(s, longer, first, ENDS));
    assert(rt_affix_whole_auto(s, first, first, ENDS));
    assert(!s->heap && !s->tag);
}

static void borrowed_text_spans(State *s) {
    static const unsigned char utf8[] = {'h', 195, 169, 'l', 'l', 'o'};
    TextBytes viewed = {0};
    const int64_t valid[] = {0, 3}, split[] = {3, 2}, empty[] = {3, 3};
    assert(rt_view_text_span(s, &viewed, utf8, sizeof(utf8), valid, UTF8) == OK);
    assert(viewed.address == (uintptr_t)utf8 && viewed.length == 3);
    TextBytes preserved = viewed;
    assert(rt_view_text_span(s, &viewed, utf8, sizeof(utf8), split, UTF8) == ERROR && s->problem == E_ENCODING);
    assert(viewed.address == preserved.address && viewed.length == preserved.length);
    rt_catch(s, NULL);
    assert(rt_view_text_span(s, &viewed, utf8, sizeof(utf8), split, STR) == OK && !viewed.length);
    assert(rt_view_text_span(s, &viewed, utf8, sizeof(utf8), empty, UTF8) == OK && !viewed.length);
    assert(!s->heap);
    static const unsigned char first[] = {'a', 0, 'b', 'a', 0, 'b'};
    static const unsigned char query[] = {'a', 0, 'b'};
    assert(rt_compare_text_span(s, NULL, 0, NULL, 0, EQ << 8));
    assert(rt_compare_text_span(s, first, 6, query, 3, GT << 8));
    assert(rt_compare_text_span_auto(s, first, 3, query, 3, EQ << 8));
    assert(rt_affix_text_span(s, first, 6, query, 3, STARTS));
    assert(rt_affix_text_span_auto(s, first, 6, query, 3, ENDS));
    assert(rt_count_text_span(s, first, 6, query, 3) == 2);
    assert(rt_count_text_span_auto(s, first, 6, query, 1) == 2);
    assert(rt_contains_text_span(s, query, 3, first, 6, 0));
    assert(!rt_contains_text_span_auto(s, query, 3, first, 6, 1));
    ScalarNumber found = rt_find_text_span(s, first + 1, 5, query, 3);
    assert(!found.reason && found.bits == 2);
    found = rt_find_text_span_auto(s, first, 2, query, 3);
    assert(found.reason == R_ABSENT && s->problem == R_ABSENT);
    rt_catch(s, NULL);
    unsigned char *out = NULL, *alias = NULL;
    TextBytes parts[] = {{(uintptr_t)first, 3}, {(uintptr_t)(first + 3), 3}};
    assert(rt_concat_text_spans(s, &out, parts, 2) == OK);
    assert(whole_text_length(out) == 6 && !memcmp(whole_text_chars(out), first, 6));
    rt_copy_whole_text(&alias, &out);
    TextBytes suffix[] = {{(uintptr_t)(whole_text_chars(out) + 1), 2}, {(uintptr_t)query, 3}};
    assert(rt_extend_text_spans(s, &out, suffix, 2) == OK);
    assert(whole_text_length(out) == 11 && !memcmp(whole_text_chars(out), "a\0ba\0b\0ba\0b", 11));
    assert(whole_text_length(alias) == 6 && !memcmp(whole_text_chars(alias), first, 6));
    size_t limit = *heap_limit(s), used = s->heap;
    unsigned char *held = out;
    static const unsigned char large[4096] = {0};
    TextBytes too_large = {(uintptr_t)large, sizeof(large)};
    *heap_limit(s) = used;
    assert(rt_extend_text_spans(s, &out, &too_large, 1) == ERROR && s->problem == E_MEMORY);
    assert(out == held && s->heap == used && whole_text_length(out) == 11);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    rt_drop_whole_text(&alias);
    rt_drop_whole_text(&out);
    assert(!s->heap);
    size_t length = DIRECT_THRESHOLD + 200;
    assert(reserve_unique_whole_text(s, &out, length, length));
    memcpy(out, &length, TEXT_PREFIX);
    memset(whole_text_chars(out), 42, length);
    TextBytes same = {(uintptr_t)(whole_text_chars(out) + 1), length - 1};
    used = s->heap;
    held = out;
    *heap_limit(s) = used;
    assert(rt_unique_extend_text_spans(s, &out, &same, 1) == ERROR && s->problem == E_MEMORY);
    assert(out == held && s->heap == used && whole_text_length(out) == length);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    assert(rt_unique_extend_text_spans(s, &out, &same, 1) == OK);
    assert(whole_text_length(out) == 2 * length - 1);
    for (size_t j = 0; j < 2 * length - 1; ++j) assert(whole_text_chars(out)[j] == 42);
    rt_drop_unique_whole_text(&out);
    assert(!s->heap);

    for (unsigned width=1; width<=2; ++width) {
        unsigned char units[8] = {'a',0,'b',0,'c',0,'d',0};
        assert(rt_unique_fixed_text(s,&out,units,3,16,width)==OK);
        assert(whole_text_length(out)==3 && !memcmp(whole_text_chars(out),units,3*width));
        held=out;
        used=s->heap;
        whole_text_owner(out)->references=37;
        assert(rt_unique_fixed_text(s,&out,units,3,2,width)==PANIC && s->problem==P_INDEX);
        assert(out==held && s->heap==used && whole_text_owner(out)->references==37);
        rt_catch(s,NULL);
        *heap_limit(s)=used;
        assert(rt_unique_fixed_text(s,&out,units,3,16,width)==ERROR && s->problem==E_MEMORY);
        assert(out==held && s->heap==used && whole_text_owner(out)->references==37);
        rt_catch(s,NULL);
        *heap_limit(s)=limit;
        assert(rt_unique_fixed_text(s,&out,whole_text_chars(out)+width,2,8,width)==OK);
        assert(whole_text_length(out)==2 && !memcmp(whole_text_chars(out),units+width,2*width));
        assert(whole_text_chars(out)[2*width]==0);
        if (width==2) assert(whole_text_chars(out)[2*width+1]==0);
        rt_drop_unique_whole_text(&out);
        assert(!s->heap);
    }
}

static void borrowed_text_slices(State *s) {
    static const unsigned char utf8[] = {'h', 195, 169, 'l', 'l', 'o'};
    TextBytes part = {(uintptr_t)utf8, sizeof(utf8)}, first = {0}, second = {0};
    unsigned char *whole = NULL, *copy = NULL;
    const int64_t valid[] = {0, 3}, nested[] = {1, 3}, split[] = {2, 3};
    assert(rt_unique_concat_text_spans(s, &whole, &part, 1) == OK);
    size_t used = s->heap;
    const unsigned char *data = whole_text_chars(whole);
    assert(rt_view_text_span(s, &first, data, sizeof(utf8), valid, UTF8) == OK);
    assert(first.address == (uintptr_t)data && first.length == 3);
    assert(rt_view_text_span(s, &second, (const unsigned char *)first.address, first.length, nested, UTF8) == OK);
    assert(second.address == (uintptr_t)data+1 && second.length == 2 && s->heap == used);
    assert(rt_view_text_span(s, &second, data, sizeof(utf8), split, UTF8) == ERROR);
    assert(s->problem == E_ENCODING && second.address == (uintptr_t)data+1 && second.length == 2);
    rt_catch(s, NULL);
    assert(rt_unique_clone_native_text(s, &copy, (const unsigned char *)second.address, second.length) == OK);
    rt_drop_unique_whole_text(&whole);
    assert(whole_text_length(copy) == 2 && !memcmp(whole_text_chars(copy), utf8+1, 2));
    rt_drop_unique_whole_text(&copy);
    assert(!s->heap);
    const int64_t empty[] = {0, 0, 1};
    assert(rt_view_text_span(s, &first, NULL, 0, empty, UTF8) == OK);
    assert(!first.address && !first.length);
}

static void native_transcoding(State *s) {
    static const unsigned char input[] = {'a', 0, 0xc3, 0xa9, 0xf0, 0x90, 0x90, 0xa8};
    static const unsigned char invalid[] = {0xff};
    Value src = bytes(input, sizeof(input)), generic = {0};
    assert(rt_transcode(s, &generic, &src, NULL, UTF16) == OK);
    size_t used = s->heap, units = (size_t)generic.length;
    unsigned char expected[32];
    assert((units + 1) * 2 <= sizeof(expected));
    memcpy(expected, data(generic), (units + 1) * 2);
    release(generic);
    assert(!s->heap);
    unsigned char *wide = NULL, *narrow = NULL;
    assert(rt_transcode_native(s, &wide, input, sizeof(input), UTF16) == OK);
    assert(whole_text_length(wide) == units && s->heap == used);
    assert(!memcmp(whole_text_chars(wide), expected, (units + 1) * 2));
    assert(rt_transcode_native(s, &narrow, whole_text_chars(wide), units, UTF8) == OK);
    assert(whole_text_length(narrow) == sizeof(input));
    assert(!memcmp(whole_text_chars(narrow), input, sizeof(input)));
    assert(whole_text_chars(narrow)[sizeof(input)] == 0);
    unsigned char *saved = wide;
    used = s->heap;
    assert(rt_transcode_native(s, &wide, NULL, (size_t)MAX_LENGTH + 1, UTF16) == ERROR);
    assert(s->problem == E_MEMORY && wide == saved && s->heap == used);
    rt_catch(s, NULL);
    assert(rt_transcode_native(s, &wide, invalid, sizeof(invalid), UTF16) == ERROR);
    assert(s->problem == E_ENCODING && wide == saved && s->heap == used);
    rt_catch(s, NULL);
    assert(rt_transcode_native(s, &narrow, whole_text_chars(wide), units, ASCII) == ERROR);
    assert(s->problem == E_ENCODING && whole_text_length(narrow) == sizeof(input) && s->heap == used);
    rt_catch(s, NULL);
    size_t limit = *heap_limit(s);
    *heap_limit(s) = used;
    assert(rt_transcode_native(s, &wide, input, sizeof(input), UTF16) == ERROR);
    assert(s->problem == E_MEMORY && wide == saved && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    /* Replacing an owner while reading its old bytes is safe, including aliases. */
    unsigned char *alias = NULL;
    rt_copy_whole_text(&alias, &wide);
    assert(rt_transcode_native(s, &wide, whole_text_chars(wide), units, UTF8) == OK);
    assert(whole_text_length(wide) == sizeof(input) && whole_text_length(alias) == units);
    assert(!memcmp(whole_text_chars(alias), expected, (units + 1) * 2));
    rt_drop_whole_text(&alias);
    rt_drop_whole_text(&wide);
    rt_drop_whole_text(&narrow);
    assert(!s->heap);
    assert(rt_transcode_native(s, &wide, NULL, 0, UTF16) == OK && whole_text_length(wide) == 0);
    assert(!whole_text_chars(wide)[0] && !whole_text_chars(wide)[1]);
    rt_drop_whole_text(&wide);
    assert(!s->heap);
}

static void native_replacements(State *s) {
    static const unsigned char text[] = {'a','a','a','a','a'}, needle[] = {'a','a'}, x[] = {'x'};
    unsigned char *out = NULL;
    TextBytes parts[] = {{(uintptr_t)text, sizeof(text)}, {(uintptr_t)needle, sizeof(needle)}, {(uintptr_t)x, sizeof(x)}};
    assert(rt_replace_spans(s, &out, parts) == OK);
    assert(whole_text_length(out) == 3 && !memcmp(whole_text_chars(out), "xxa", 4));
    assert(rt_replace_spans_auto(s, &out, parts) == OK && whole_text_length(out) == 3);
    unsigned char *saved = out;
    size_t used = s->heap;
    parts[1].length = 0;
    assert(rt_replace_spans(s, &out, parts) == ERROR && s->problem == E_SEPARATOR);
    assert(out == saved && s->heap == used);
    rt_catch(s, NULL);
    parts[1].length = sizeof(needle);
    size_t limit = *heap_limit(s);
    *heap_limit(s) = used;
    assert(rt_replace_spans(s, &out, parts) == ERROR && s->problem == E_MEMORY);
    assert(out == saved && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    parts[2] = (TextBytes){0};
    assert(rt_replace_spans(s, &out, parts) == OK && whole_text_length(out) == 1);
    assert(whole_text_chars(out)[0] == 'a' && whole_text_chars(out)[1] == 0);
    rt_drop_whole_text(&out);
    assert(!s->heap);

    static const unsigned char utf8[] = {'a',0xf0,0x90,0x90,0xa8,'b',0xf0,0x90,0x90,0xa8};
    unsigned char *wide = NULL, *query = NULL, *replacement = NULL, *alias = NULL;
    assert(rt_transcode_native(s, &wide, utf8, sizeof(utf8), UTF16) == OK);
    assert(rt_transcode_native(s, &query, utf8 + 1, 4, UTF16) == OK);
    assert(rt_transcode_native(s, &replacement, utf8 + 5, 1, UTF16) == OK);
    rt_copy_whole_text(&alias, &wide);
    assert(rt_replace_whole16(s, &wide, wide, query, replacement) == OK);
    assert(whole_text_length(wide) == 4 && whole_text_length(alias) == 6);
    for (unsigned j = 0; j < 4; ++j) assert(read_unit16(whole_text_chars(wide) + j * 2) == (j ? 'b' : 'a'));
    assert(!read_unit16(whole_text_chars(wide) + 8));
    TextBytes ranged[] = {{(uintptr_t)whole_text_chars(alias), 6},
                          {(uintptr_t)whole_text_chars(alias) + 2, 2},
                          {(uintptr_t)whole_text_chars(alias) + 6, 1}};
    assert(rt_replace_spans16(s, &alias, ranged) == OK && whole_text_length(alias) == 4);
    assert(!memcmp(whole_text_chars(alias), whole_text_chars(wide), 10));
    rt_drop_whole_text(&alias);
    rt_drop_whole_text(&wide);
    rt_drop_whole_text(&query);
    rt_drop_whole_text(&replacement);
    assert(!s->heap);

    unsigned char *unique = NULL;
    assert(rt_unique_clone_native_text(s, &unique, (const unsigned char *)"aaaaa", 5) == OK);
    whole_text_owner(unique)->references = 23;
    TextBytes unique_parts[] = {{(uintptr_t)whole_text_chars(unique), 5},
                                {(uintptr_t)whole_text_chars(unique), 2},
                                {(uintptr_t)"x", 1}};
    saved = unique;
    used = s->heap;
    *heap_limit(s) = used;
    assert(rt_unique_replace_spans(s, &unique, unique_parts) == ERROR && s->problem == E_MEMORY);
    assert(unique == saved && s->heap == used && whole_text_owner(unique)->references == 23);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    assert(rt_unique_replace_spans(s, &unique, unique_parts) == OK);
    assert(whole_text_length(unique) == 3 && !memcmp(whole_text_chars(unique), "xxa", 4));
    whole_text_owner(unique)->references = 23;
    rt_drop_unique_whole_text(&unique);
    assert(!s->heap);

    uint16_t wide_parts[] = {0x61, 0xd801, 0xdc28, 0x62, 0xd801, 0xdc28};
    assert(rt_unique_clone_native_text16(s, &unique, (const unsigned char *)wide_parts, 6) == OK);
    whole_text_owner(unique)->references = 23;
    TextBytes unique_wide[] = {{(uintptr_t)whole_text_chars(unique), 6},
                               {(uintptr_t)whole_text_chars(unique) + 2, 2},
                               {(uintptr_t)whole_text_chars(unique) + 6, 1}};
    assert(rt_unique_replace_spans16(s, &unique, unique_wide) == OK);
    assert(whole_text_length(unique) == 4);
    for (unsigned j = 0; j < 4; ++j)
        assert(read_unit16(whole_text_chars(unique) + j * 2) == (j ? 'b' : 'a'));
    whole_text_owner(unique)->references = 23;
    rt_drop_unique_whole_text(&unique);
    assert(!s->heap);

    uint32_t random = 17;
    for (unsigned trial = 0; trial < 160; ++trial) {
        unsigned char hay[80], find[24], put[12];
        size_t n = trial % sizeof(hay), m = 1 + trial % sizeof(find), k = trial % sizeof(put);
        for (size_t j = 0; j < n; ++j) {
            random = random * UINT32_C(1664525) + UINT32_C(1013904223);
            hay[j] = 'a' + (unsigned char)((random >> 24) % 3);
        }
        for (size_t j = 0; j < m; ++j) {
            random = random * UINT32_C(1664525) + UINT32_C(1013904223);
            find[j] = 'a' + (unsigned char)((random >> 24) % 3);
        }
        for (size_t j = 0; j < k; ++j) {
            random = random * UINT32_C(1664525) + UINT32_C(1013904223);
            put[j] = (unsigned char)(random >> 24);
        }
        if (trial % 4 == 0 && n >= m) {
            memcpy(find, hay, m);
            if (n >= 2*m) memcpy(hay + m, find, m);
        }
        unsigned char expected[80 * 12 + 1];
        size_t produced = 0;
        for (size_t j = 0; j < n;) {
            if (m <= n - j && !memcmp(hay + j, find, m)) {
                memcpy(expected + produced, put, k);
                produced += k;
                j += m;
            } else expected[produced++] = hay[j++];
        }
        expected[produced] = 0;
        TextBytes packet[] = {{(uintptr_t)hay,n}, {(uintptr_t)find,m}, {(uintptr_t)put,k}};
        Value legacy = {0};
        assert(rt_store_replaced_spans(s, &legacy, packet) == OK);
        assert(rt_replace_spans_auto(s, &out, packet) == OK);
        assert(whole_text_length(out) == produced && legacy.length == (int64_t)produced);
        assert(legacy.stride == 1);
        assert(!memcmp(whole_text_chars(out), expected, produced + 1));
        assert(!memcmp(data(legacy), expected, produced + 1));
        assert(allocated_bytes(whole_text_owner(out)) == allocated_bytes(legacy.owner));
        release(legacy);
    }
    rt_drop_whole_text(&out);
    assert(!s->heap);
}

static void native_trims(State *s) {
    static const unsigned char raw[] = {' ', '\t', 'x', 'y', 'x', '\n'};
    TextBytes span = rt_trim_native_byte(raw, sizeof(raw), STRIP);
    assert(span.address == (uintptr_t)raw + 2 && span.length == 3);
    span = rt_trim_set_native_byte(raw + 2, 3, raw + 2, 1, STRIP);
    assert(span.address == (uintptr_t)raw + 3 && span.length == 1);
    span = rt_trim_set_native_byte(raw, sizeof(raw), NULL, 0, STRIP);
    assert(span.address == (uintptr_t)raw && span.length == sizeof(raw));
    static const unsigned char unicode[] = {0xe3, 0x80, 0x80, 'x', 0xf0, 0x90, 0x90, 0xa8, 'y',
                                             0xc2, 0xa0};
    span = rt_trim_native8(unicode, sizeof(unicode), STRIP);
    assert(span.address == (uintptr_t)unicode + 3 && span.length == 6);
    span = rt_trim_native8(unicode, sizeof(unicode), LSTRIP);
    assert(span.address == (uintptr_t)unicode + 3 && span.length == 8);
    span = rt_trim_native8(unicode, sizeof(unicode), RSTRIP);
    assert(span.address == (uintptr_t)unicode && span.length == 9);
    unsigned char *owner = NULL;
    assert(rt_unique_transcode_native(s, &owner, unicode, sizeof(unicode), UTF16) == OK);
    size_t used = s->heap;
    span = rt_trim_native16(whole_text_chars(owner), whole_text_length(owner), STRIP);
    assert(span.address == (uintptr_t)whole_text_chars(owner) + 2 && span.length == 4);
    assert(s->heap == used);
    const unsigned char *inner = (const unsigned char *)span.address;
    static const uint16_t set[] = {'x','y'};
    span = rt_trim_set_native16(inner, span.length, (const unsigned char *)set, 2, STRIP);
    assert(span.address == (uintptr_t)inner + 2 && span.length == 2 && s->heap == used);
    unsigned char *saved = NULL;
    assert(!rt_unique_clone_native_text16(s, &saved, (const unsigned char *)span.address, span.length));
    rt_drop_unique_whole_text(&owner);
    assert(whole_text_length(saved) == 2);
    assert(read_unit16(whole_text_chars(saved)) == 0xd801);
    assert(read_unit16(whole_text_chars(saved) + 2) == 0xdc28);
    rt_drop_unique_whole_text(&saved);
    assert(!s->heap);
}

static void native_wide_count(State *s) {
    const unsigned char storage[] = {0xff, 0xe9, 0, 0x34, 0xd8, 0x1e, 0xdd, 0xe9, 0, 0, 0, 0xe9, 0};
    const unsigned char query[] = {0xe9, 0};
    const unsigned char pair[] = {0x34, 0xd8, 0x1e, 0xdd};
    const unsigned char zero[] = {0, 0};
    assert(rt_count_wide_span(s, storage + 1, 6, query, 1) == 3);
    assert(rt_count_wide_span(s, storage + 1, 6, pair, 2) == 1);
    assert(rt_count_wide_span(s, storage + 1, 6, zero, 1) == 1);
    assert(rt_count_wide_span(s, storage + 1, 6, NULL, 0) == 7);
    assert(rt_count_wide_span(s, NULL, 0, query, 1) == 0);
    assert(!s->heap);
}

static void native_validation(State *s) {
    static const unsigned char valid[] = {'a', 0, 0xc3, 0xa9, 0xf0, 0x90, 0x90, 0xa8};
    static const unsigned char invalid[][4] = {{0xc0, 0x80}, {0xed, 0xa0, 0x80}, {0xf4, 0x90, 0x80, 0x80},
                                               {0xf0, 0x90, 0x90}, {0x80}};
    const unsigned lengths[] = {2, 3, 4, 3, 1};
    assert(rt_validate_span(s, NULL, 0, UTF8) == OK);
    assert(rt_validate_span(s, valid, sizeof(valid), UTF8) == OK);
    assert(rt_validate_span_auto(s, valid, sizeof(valid), UTF8) == OK);
    assert(rt_validate_span(s, valid, 2, ASCII) == OK);
    assert(rt_validate_span(s, valid, sizeof(valid), ASCII) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    for (unsigned i = 0; i < sizeof(lengths) / sizeof(*lengths); ++i) {
        assert(rt_validate_span(s, invalid[i], lengths[i], UTF8) == ERROR && s->problem == E_ENCODING);
        rt_catch(s, NULL);
    }
    unsigned char ascii[513];
    memset(ascii, 'q', sizeof(ascii));
    assert(rt_validate_span(s, ascii, sizeof(ascii), ASCII) == OK);
    assert(rt_validate_span_auto(s, ascii, sizeof(ascii), ASCII) == OK);
    ascii[sizeof(ascii)-1] = 0xff;
    assert(rt_validate_span_auto(s, ascii, sizeof(ascii), UTF8) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    unsigned char *source = NULL, *destination = NULL;
    assert(!rt_unique_clone_native_text(s, &source, invalid[0], lengths[0]));
    assert(!rt_unique_clone_native_text(s, &destination, valid, sizeof(valid)));
    unsigned char *held_source = source, *held_destination = destination;
    whole_text_owner(source)->references = 29;
    whole_text_owner(destination)->references = 31;
    size_t used = s->heap;
    assert(rt_validate_span(s, whole_text_chars(source), whole_text_length(source), UTF8) == ERROR);
    assert(source == held_source && destination == held_destination && s->heap == used);
    assert(whole_text_owner(source)->references == 29 && whole_text_owner(destination)->references == 31);
    rt_catch(s, NULL);
    assert(!rt_unique_clone_native_text(s, &source, valid, sizeof(valid)));
    held_source = source;
    whole_text_owner(source)->references = 37;
    assert(!rt_validate_span(s, whole_text_chars(source), whole_text_length(source), UTF8));
    rt_move_unique_whole_text(&destination, &source);
    assert(!source && destination == held_source && whole_text_owner(destination)->references == 37);
    rt_drop_unique_whole_text(&destination);
    assert(!s->heap);
}

static void native_cases(State *s) {
    static const uint32_t alphabet[] = {'a', 'Z', 0, 0xdf, 0x130, 0x3a3, 0x391, 0x301, 0x10428,
                                        0xfb03, 0x1f600, 0x7ff, 0x800, 0x10ffff, 0x20};
    uint32_t random = 3;
    for (unsigned mode = 0; mode < 3; ++mode) {
        Type type = mode == 0 ? STR : mode == 1 ? UTF8 : UTF16;
        unsigned width = mode == 2 ? 2 : 1;
        int (*convert)(State *, unsigned char **, const unsigned char *, size_t, bool) =
            mode == 0 ? rt_case_native_byte : mode == 1 ? rt_case_native8 : rt_case_native16;
        unsigned char *native = NULL;
        for (unsigned trial = 0; trial < 128; ++trial) {
            unsigned char input[256];
            size_t n = 0;
            for (unsigned j = 0; j < trial % 48; ++j) {
                random = random * UINT32_C(1664525) + UINT32_C(1013904223);
                uint32_t scalar = alphabet[random % (sizeof(alphabet) / sizeof(*alphabet))];
                if (!mode) input[n++] = (unsigned char)(random >> 16);
                else if (mode == 1) n += encode_utf8(input + n, scalar);
                else n += encode_utf16(input + n * 2, scalar);
            }
            /* Generic path is a separate ABI; both must produce the same
               units, terminator and allocation behavior without mutating source. */
            for (unsigned up = 0; up < 2; ++up) {
                Value source = {.bits = (uintptr_t)input, .length = (int64_t)n, .stride = width}, generic = {0};
                assert(rt_case(s, &generic, &source, NULL, (type << 8) | (up ? UPPER : LOWER)) == OK);
                assert(convert(s, &native, input, n, up) == OK);
                assert(whole_text_length(native) == (size_t)generic.length);
                assert(!memcmp(whole_text_chars(native), data(generic), (whole_text_length(native) + 1) * width));
                assert(allocated_bytes(whole_text_owner(native)) == allocated_bytes(generic.owner));
                release(generic);
            }
        }
        unsigned char *saved = native;
        size_t used = s->heap, limit = *heap_limit(s);
        assert(convert(s, &native, NULL, (size_t)MAX_LENGTH + 1, false) == ERROR);
        assert(native == saved && s->heap == used && s->problem == E_MEMORY);
        rt_catch(s, NULL);
        *heap_limit(s) = used;
        assert(convert(s, &native, whole_text_chars(native), whole_text_length(native), false) == ERROR);
        assert(native == saved && s->heap == used && s->problem == E_MEMORY);
        rt_catch(s, NULL);
        *heap_limit(s) = limit;
        unsigned char *alias = NULL;
        rt_copy_whole_text(&alias, &native);
        assert(convert(s, &native, whole_text_chars(native), whole_text_length(native), true) == OK);
        assert(alias == saved);
        rt_drop_whole_text(&alias);
        rt_drop_whole_text(&native);
        assert(!s->heap);
    }
}

static void native_text_copies(State *s) {
    static const unsigned char raw[] = {'a', 0, 'b', 'c'};
    static const uint16_t wide[] = {'x', 0xd83d, 0xde00, 'y'};
    for (unsigned width = 1; width <= 2; ++width) {
        int (*copy)(State *, unsigned char **, const unsigned char *, size_t) =
            width == 1 ? rt_clone_native_text : rt_clone_native_text16;
        const unsigned char *data = width == 1 ? raw : (const unsigned char *)wide;
        unsigned char *header = NULL, *snapshot = NULL;
        assert(copy(s, &header, data, 4) == OK);
        const unsigned char *part = whole_text_chars(header) + width;
        assert(copy(s, &snapshot, part, 2) == OK);
        assert(whole_text_length(snapshot) == 2);
        assert(!memcmp(whole_text_chars(snapshot), data + width, 2 * width));
        assert(!memcmp(whole_text_chars(header), data, 4 * width));
        assert(whole_text_owner(snapshot) != whole_text_owner(header));
        size_t used = s->heap, limit = *heap_limit(s);
        unsigned char *saved = snapshot;
        *heap_limit(s) = used;
        assert(copy(s, &snapshot, part, 2) == ERROR && s->problem == E_MEMORY);
        assert(snapshot == saved && s->heap == used);
        rt_catch(s, NULL);
        *heap_limit(s) = limit;
        assert(copy(s, &header, part, 2) == OK);
        assert(!memcmp(whole_text_chars(header), data + width, 2 * width));
        assert(!memcmp(whole_text_chars(snapshot), data + width, 2 * width));
        assert(width == 2 ? !read_unit16(whole_text_chars(header) + 4) : !whole_text_chars(header)[2]);
        rt_drop_whole_text(&snapshot);
        rt_drop_whole_text(&header);
        assert(!s->heap);
    }
}

/* A returned unique header can be read by any independent transform.
 * Nothing may consume or retain that header, even when replacement of
 * an already owned destination fails under its exact heap ceiling. */
static void independent_native_text_transforms(State *s) {
    static const unsigned char raw[] = {'a','b','C','d'};
    static const unsigned char upper[] = {'A','B','C','D'};
    static const unsigned char reversed[] = {'d','C','b','a'};
    unsigned char *source=NULL,*caps=NULL,*back=NULL,*wide=NULL;
    assert(rt_unique_clone_native_text(s,&source,raw,sizeof(raw))==OK);
    unsigned char *original=source;
    const unsigned char *data=whole_text_chars(source);
    assert(rt_unique_case_native_byte(s,&caps,data,sizeof(raw),true)==OK);
    assert(rt_unique_reverse_native_byte(s,&back,data,sizeof(raw))==OK);
    assert(rt_unique_transcode_native(s,&wide,data,sizeof(raw),UTF16)==OK);
    assert(source==original && whole_text_length(source)==4 && !memcmp(data,raw,4));
    assert(source!=caps && source!=back && source!=wide && caps!=back && caps!=wide && back!=wide);
    assert(whole_text_length(caps)==4 && !memcmp(whole_text_chars(caps),upper,4));
    assert(whole_text_length(back)==4 && !memcmp(whole_text_chars(back),reversed,4));
    assert(whole_text_length(wide)==4);
    for (size_t j=0;j<4;++j) assert(read_unit16(whole_text_chars(wide)+2*j)==raw[j]);
    unsigned char *old_caps=caps,*old_back=back,*old_wide=wide;
    size_t used=s->heap,limit=*heap_limit(s);
    *heap_limit(s)=used;
    assert(rt_unique_case_native_byte(s,&caps,data,sizeof(raw),false)==ERROR && s->problem==E_MEMORY);
    assert(caps==old_caps && s->heap==used && !memcmp(whole_text_chars(caps),upper,4));
    rt_catch(s,NULL);
    assert(rt_unique_reverse_native_byte(s,&back,data,sizeof(raw))==ERROR && s->problem==E_MEMORY);
    assert(back==old_back && s->heap==used && !memcmp(whole_text_chars(back),reversed,4));
    rt_catch(s,NULL);
    assert(rt_unique_transcode_native(s,&wide,data,sizeof(raw),UTF16)==ERROR && s->problem==E_MEMORY);
    assert(wide==old_wide && s->heap==used);
    rt_catch(s,NULL);
    *heap_limit(s)=limit;
    assert(source==original && whole_text_length(source)==4 && !memcmp(data,raw,4));
    for (size_t j=0;j<4;++j) assert(read_unit16(whole_text_chars(wide)+2*j)==raw[j]);
    rt_drop_unique_whole_text(&source);
    // Independent products remain readable after the source dies.
    assert(!memcmp(whole_text_chars(caps),upper,4) && !memcmp(whole_text_chars(back),reversed,4));
    rt_drop_unique_whole_text(&caps);rt_drop_unique_whole_text(&back);rt_drop_unique_whole_text(&wide);
    assert(!s->heap);
}

/* Several statically dead self aliases can appear in one growing
 * concatenation. Both byte and wide packets must remap the original
 * prefix after growth, while failure keeps that prefix unchanged. */
static void multiple_self_text_spans(State *s) {
    for (unsigned width=1;width<=2;++width) {
        unsigned char *owner=NULL;
        size_t count=DIRECT_THRESHOLD/width+100,limit=*heap_limit(s);
        assert(width==1 ? reserve_unique_whole_text(s,&owner,count,count) :
                          reserve_unique_whole_text16(s,&owner,count,count));
        memcpy(owner,&count,TEXT_PREFIX);
        unsigned char *data=whole_text_chars(owner);
        if (width==1) {
            memset(data,'x',count);
            data[0]='a';data[count-1]='b';data[count]=0;
        } else {
            for (size_t j=0;j<count;++j) store_unit16(data+2*j,'x');
            store_unit16(data,'a');store_unit16(data+2*(count-1),'b');store_unit16(data+2*count,0);
        }
        const unsigned char colon8=':';
        const uint16_t colon16=':';
        TextBytes parts[]={{(uintptr_t)data,count},
            {(uintptr_t)(width==1 ? &colon8 : (const unsigned char *)&colon16),1},
            {(uintptr_t)(data+width),count-1}};
        unsigned char *original=owner;
        size_t used=s->heap;
        *heap_limit(s)=used;
        int (*extend)(State *,unsigned char **,const TextBytes *,unsigned)=
            width==1?rt_unique_extend_text_spans:rt_unique_extend_wide_spans;
        assert(extend(s,&owner,parts,3)==ERROR && s->problem==E_MEMORY);
        assert(owner==original && s->heap==used && whole_text_length(owner)==count);
        assert(width==1 ? data[0]=='a' && data[count-1]=='b' :
                          read_unit16(data)=='a' && read_unit16(data+2*(count-1))=='b');
        rt_catch(s,NULL);
        *heap_limit(s)=limit;
        assert(extend(s,&owner,parts,3)==OK && whole_text_length(owner)==3*count);
        data=whole_text_chars(owner);
        for (size_t j=0;j<3*count;++j) {
            unsigned char expected=j==2*count?':':j==0||j==count?'a':
                j==count-1||j==2*count-1||j==3*count-1?'b':'x';
            assert((width==1?data[j]:read_unit16(data+2*j))==expected);
        }
        assert(width==1?!data[3*count]:!read_unit16(data+6*count));
        rt_drop_unique_whole_text(&owner);
        assert(!s->heap);
    }
}

/* Statically known whole-header self aliases use a compact header
 * packet. Its immediate mask selects only the old owner's suffixes;
 * a remap must not change independent headers or the old prefix. */
static void native_whole_self_parts(State *s) {
    for (unsigned width=1;width<=2;++width) {
        unsigned char *owner=NULL;
        size_t count=DIRECT_THRESHOLD/width+13,limit=*heap_limit(s);
        assert(width==1 ? reserve_unique_whole_text(s,&owner,count,count) :
                          reserve_unique_whole_text16(s,&owner,count,count));
        memcpy(owner,&count,TEXT_PREFIX);
        unsigned char *data=whole_text_chars(owner);
        if (width==1) {
            memset(data,'x',count);
            data[0]='a';data[count-1]='b';data[count]=0;
        } else {
            for (size_t j=0;j<count;++j) store_unit16(data+2*j,'x');
            store_unit16(data,'a');store_unit16(data+2*(count-1),'b');store_unit16(data+2*count,0);
        }
        _Alignas(uint64_t) unsigned char suffix[TEXT_PREFIX+4]={0};
        size_t one=1;
        memcpy(suffix,&one,TEXT_PREFIX);
        if (width==1) suffix[TEXT_PREFIX]=':';
        else store_unit16(suffix+TEXT_PREFIX,':');
        unsigned char *parts[]={owner,suffix,owner};
        unsigned char *original=owner;
        size_t used=s->heap;
        *heap_limit(s)=used;
        int (*extend)(State *,unsigned char **,unsigned char *const *,unsigned,uint64_t)=
            width==1?rt_unique_extend_self_parts:rt_unique_extend_self_parts16;
        assert(extend(s,&owner,parts,3,5)==ERROR && s->problem==E_MEMORY);
        assert(owner==original && s->heap==used && whole_text_length(owner)==count);
        assert(width==1?data[0]=='a' && data[count-1]=='b':
                         read_unit16(data)=='a' && read_unit16(data+2*(count-1))=='b');
        rt_catch(s,NULL);
        *heap_limit(s)=limit;
        assert(extend(s,&owner,parts,3,5)==OK && whole_text_length(owner)==3*count+1);
        data=whole_text_chars(owner);
        for (size_t j=0;j<3*count+1;++j) {
            unsigned char expected=j==2*count?':':j==0||j==count||j==2*count+1?'a':
                j==count-1||j==2*count-1||j==3*count?'b':'x';
            assert((width==1?data[j]:read_unit16(data+2*j))==expected);
        }
        assert(width==1?!data[3*count+1]:!read_unit16(data+2*(3*count+1)));
        assert(whole_text_length(suffix)==1);
        rt_drop_unique_whole_text(&owner);
        assert(!s->heap);
    }
}

static void native_text_edits(State *s) {
    unsigned char *ascii = NULL;
    assert(rt_clone_native_text(s, &ascii, (const unsigned char *)"abc", 3) == OK);
    assert(rt_set_whole_ascii(s, &ascii, 128, 1, 0) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    assert(whole_text_chars(ascii)[1] == 'b');
    assert(rt_set_whole_text(s, &ascii, 128, 1, 0) == OK);
    assert(whole_text_chars(ascii)[1] == 128);
    rt_drop_whole_text(&ascii);
    assert(!s->heap);
    static const unsigned char raw[] = {'a', 0xc3, 0xa9, 'z'};
    static const uint16_t wide[] = {'a', 0xd83d, 0xde00, 'z'};
    for (unsigned width = 1; width <= 2; ++width) {
        int (*copy)(State *, unsigned char **, const unsigned char *, size_t) =
            width == 1 ? rt_clone_native_text : rt_clone_native_text16;
        int (*edit)(State *, unsigned char **, uint64_t, uint64_t, unsigned) =
            width == 1 ? rt_set_whole_utf8 : rt_set_whole_text16;
        unsigned flags = width == 1 ? UTF8 : UTF16;
        const unsigned char *input = width == 1 ? raw : (const unsigned char *)wide;
        unsigned char *header = NULL, *alias = NULL;
        assert(copy(s, &header, input, 4) == OK);
        rt_copy_whole_text(&alias, &header);
        size_t used = s->heap, limit = *heap_limit(s);
        *heap_limit(s) = used;
        assert(edit(s, &header, 'z', UINT64_MAX, flags | RELATIVE) == OK);
        assert(edit(s, &header, 'x', 4, flags) == PANIC && s->problem == P_INDEX);
        rt_catch(s, NULL);
        assert(edit(s, &header, 'x', 1, flags) == ERROR && s->problem == E_ENCODING);
        rt_catch(s, NULL);
        assert(edit(s, &header, 'x', 0, flags) == ERROR && s->problem == E_MEMORY);
        rt_catch(s, NULL);
        assert(header == alias && s->heap == used && !memcmp(whole_text_chars(header), input, 4 * width));
        *heap_limit(s) = limit;
        assert(edit(s, &header, 'x', 0, flags) == OK);
        assert(header != alias && whole_text_length(header) == 4);
        assert(whole_text_chars(header)[0] == 'x' && !memcmp(whole_text_chars(alias), input, 4 * width));
        assert(width == 2 ? !read_unit16(whole_text_chars(header) + 8) : !whole_text_chars(header)[4]);
        assert(edit(s, &header, width == 1 ? 0xaa : 0xde01, 2, flags) == OK);
        rt_drop_whole_text(&header);
        rt_drop_whole_text(&alias);
        assert(!s->heap);

        int (*unique_copy)(State *, unsigned char **, const unsigned char *, size_t) =
            width == 1 ? rt_unique_clone_native_text : rt_unique_clone_native_text16;
        int (*unique_edit)(State *, unsigned char *, uint64_t, uint64_t, unsigned) =
            width == 1 ? rt_set_unique_whole_utf8 : rt_set_unique_whole_text16;
        assert(!unique_copy(s, &header, input, 4));
        Allocation *owner = whole_text_owner(header);
        owner->references = 29; // Unique edits must not read a reference count.
        used = s->heap;
        *heap_limit(s) = used;
        assert(unique_edit(s, header, 'x', 4, flags) == PANIC && s->problem == P_INDEX);
        rt_catch(s, NULL);
        assert(unique_edit(s, header, 'x', 1, flags) == ERROR && s->problem == E_ENCODING);
        rt_catch(s, NULL);
        assert(!memcmp(whole_text_chars(header), input, 4 * width));
        assert(unique_edit(s, header, 'x', 0, flags) == OK);
        assert(unique_edit(s, header, 'Z', UINT64_MAX, flags | RELATIVE) == OK);
        assert(unique_edit(s, header, width == 1 ? 0xaa : 0xde01, 2, flags) == OK);
        assert(whole_text_owner(header) == owner && owner->references == 29 && s->heap == used);
        assert(whole_text_chars(header)[0] == 'x' && whole_text_chars(header)[3 * width] == 'Z');
        assert(width == 2 ? !read_unit16(whole_text_chars(header) + 8) : !whole_text_chars(header)[4]);
        *heap_limit(s) = limit;
        rt_drop_unique_whole_text(&header);
        assert(!s->heap);
    }
    assert(!rt_unique_clone_native_text(s, &ascii, (const unsigned char *)"abc", 3));
    size_t limit = *heap_limit(s), used = s->heap;
    whole_text_owner(ascii)->references = 23;
    *heap_limit(s) = used;
    assert(rt_set_unique_whole_ascii(s, ascii, 128, 1, 0) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    assert(whole_text_chars(ascii)[1] == 'b');
    assert(rt_set_unique_whole_text(s, ascii, 128, 1, 0) == OK);
    assert(whole_text_chars(ascii)[1] == 128 && whole_text_owner(ascii)->references == 23 && s->heap == used);
    *heap_limit(s) = limit;
    rt_drop_unique_whole_text(&ascii);
    assert(!s->heap);
}

static void native_reversals(State *s) {
    static const uint32_t alphabet[] = {'a', 0, 0x7ff, 0x800, 0x301, 0x1f600, 0x10ffff};
    for (unsigned mode = 0; mode < 3; ++mode) {
        Type type = mode == 0 ? STR : mode == 1 ? UTF8 : UTF16;
        size_t width = mode == 2 ? 2 : 1;
        int (*reverse)(State *, unsigned char **, const unsigned char *, size_t) =
            mode == 0 ? rt_reverse_native_byte : mode == 1 ? rt_reverse_native8 : rt_reverse_native16;
        unsigned char *native = NULL;
        for (size_t trial = 0; trial <= sizeof(alphabet) / sizeof(*alphabet); ++trial) {
            unsigned char input[32] = {0}, expected[32] = {0};
            size_t n = 0, m = 0;
            for (size_t j = 0; j < trial; ++j) {
                uint32_t scalar = alphabet[j], rev = alphabet[trial - 1 - j];
                if (mode == 0) {
                    input[n++] = (unsigned char)scalar;
                    expected[m++] = (unsigned char)rev;
                } else if (mode == 1) {
                    n += encode_utf8(input + n, scalar);
                    m += encode_utf8(expected + m, rev);
                } else {
                    n += encode_utf16(input + n * 2, scalar);
                    m += encode_utf16(expected + m * 2, rev);
                }
            }
            assert(n == m && reverse(s, &native, input, n) == OK);
            assert(whole_text_length(native) == n);
            assert(!memcmp(whole_text_chars(native), expected, (n + 1) * width));
            Value source = {.bits = (uintptr_t)input, .length = (int64_t)n, .stride = (int64_t)width}, generic = {0};
            assert(rt_reversed(s, &generic, &source, NULL, (type << 8) | TEXT_REVERSED) == OK);
            assert(generic.length == (int64_t)n && !memcmp(data(generic), expected, (n + 1) * width));
            release(generic);
            unsigned char *saved = native;
            size_t limit = *heap_limit(s), used = s->heap;
            *heap_limit(s) = used;
            assert(reverse(s, &native, whole_text_chars(native), n) == ERROR);
            assert(native == saved && s->heap == used && s->problem == E_MEMORY);
            rt_catch(s, NULL);
            *heap_limit(s) = limit;
            unsigned char *alias = NULL;
            rt_copy_whole_text(&alias, &native);
            assert(reverse(s, &native, whole_text_chars(native), n) == OK);
            assert(!memcmp(whole_text_chars(native), input, (n + 1) * width));
            assert(!memcmp(whole_text_chars(alias), expected, (n + 1) * width));
            rt_drop_whole_text(&alias);
        }
        rt_drop_whole_text(&native);
        assert(!s->heap);
    }
}

static void native_wide_views(State *s) {
    unsigned char *header = NULL;
    static const unsigned char input[] = {'a', 0xf0, 0x90, 0x90, 0xa8, 'b'};
    assert(rt_unique_transcode_native(s, &header, input, sizeof(input), UTF16) == OK);
    assert(whole_text_length(header) == 4);
    const int64_t good[] = {1, 3, 1}, split[] = {2, 3, 1}, nested[] = {0, 2, 1};
    TextBytes span = {0};
    assert(rt_view_text_span16(s, &span, whole_text_chars(header), 4, good, UTF16) == OK);
    assert(span.length == 2 && span.address == (uintptr_t)(whole_text_chars(header) + 2));
    assert(rt_view_text_span16(s, &span, whole_text_chars(header), 4, split, UTF16) == ERROR);
    assert(s->problem == E_ENCODING && span.length == 2);
    rt_catch(s, NULL);
    TextBytes first = span, second = {0};
    assert(rt_view_text_span16(s, &second, (const unsigned char *)first.address, first.length, nested, UTF16) == OK);
    assert(second.length == 2 && second.address == first.address);
    assert(rt_view_text_span16(s, &second, whole_text_chars(header), 4, split, UTF16) == ERROR);
    assert(s->problem == E_ENCODING && second.length == 2 && second.address == first.address);
    rt_catch(s, NULL);
    unsigned char *copy = NULL;
    assert(rt_unique_clone_native_text16(s, &copy, (const unsigned char *)second.address, second.length) == OK);
    rt_drop_unique_whole_text(&header);
    assert(read_unit16(whole_text_chars(copy)) == 0xd801);
    assert(read_unit16(whole_text_chars(copy)+2) == 0xdc28);
    rt_drop_unique_whole_text(&copy);
    assert(!s->heap);
    assert(rt_unique_transcode_native(s, &header, input, sizeof(input), UTF16) == OK);
    assert(rt_view_text_span16(s, &span, whole_text_chars(header), 4, good, UTF16) == OK);
    assert(rt_unique_extend_wide_spans(s, &header, &span, 1) == OK && whole_text_length(header) == 6);
    assert(read_unit16(whole_text_chars(header) + 8) == 0xd801);
    assert(read_unit16(whole_text_chars(header) + 10) == 0xdc28);
    assert(!read_unit16(whole_text_chars(header) + 12));
    rt_drop_unique_whole_text(&header);
    assert(!s->heap);
    // A large interior UTF-16 span survives a moved backing allocation,
    // with byte offsets distinct from code-unit lengths. Failure must
    // leave the complete original generation accessible.
    size_t count = DIRECT_THRESHOLD/2 + 200, limit = *heap_limit(s);
    assert(reserve_unique_whole_text16(s, &header, count, count));
    memcpy(header,&count,TEXT_PREFIX);
    for (size_t j=0;j<count;++j) store_unit16(whole_text_chars(header)+2*j,'x');
    store_unit16(whole_text_chars(header)+2,0xd801);
    store_unit16(whole_text_chars(header)+4,0xdc28);
    store_unit16(whole_text_chars(header)+2*count,0);
    TextBytes same={(uintptr_t)(whole_text_chars(header)+2),count-1};
    unsigned char *old=header;
    size_t used=s->heap;
    *heap_limit(s)=used;
    assert(rt_unique_extend_wide_spans(s,&header,&same,1)==ERROR && s->problem==E_MEMORY);
    assert(header==old && s->heap==used && whole_text_length(header)==count);
    assert(read_unit16(whole_text_chars(header)+2)==0xd801 && read_unit16(whole_text_chars(header)+4)==0xdc28);
    rt_catch(s,NULL);
    *heap_limit(s)=limit;
    assert(rt_unique_extend_wide_spans(s,&header,&same,1)==OK && whole_text_length(header)==2*count-1);
    assert(read_unit16(whole_text_chars(header)+2*count)==0xd801);
    assert(read_unit16(whole_text_chars(header)+2*(count+1))==0xdc28);
    assert(read_unit16(whole_text_chars(header)+2*(2*count-2))=='x');
    assert(!read_unit16(whole_text_chars(header)+2*(2*count-1)));
    rt_drop_unique_whole_text(&header);
    assert(!s->heap);
}

static void native_wide_predicates(State *s) {
    struct { size_t length; uint16_t units[7]; } text = {7, {233, 0xd801, 0xdc28, 233, 0xd801, 0xdc28, 233}};
    struct { size_t length; uint16_t units[3]; } pat = {3, {233, 0xd801, 0xdc28}};
    struct { size_t length; uint16_t units[1]; } a = {1, {256}}, b = {1, {255}}, end = {1, {233}};
    unsigned char *hay = (unsigned char *)&text, *needle = (unsigned char *)&pat;
    unsigned char *left = (unsigned char *)&a, *right = (unsigned char *)&b;
    assert(rt_compare_whole16(s, left, right, GT << 8));
    assert(rt_compare_whole16(s, right, left, LT << 8));
    assert(rt_compare_whole16(s, left, left, EQ << 8));
    assert(rt_compare_whole16(s, NULL, NULL, EQ << 8));
    assert(rt_affix_whole16(s, hay, needle, STARTS));
    assert(!rt_affix_whole16(s, hay, needle, ENDS));
    assert(rt_affix_whole16(s, hay, (unsigned char *)&end, ENDS));
    assert(rt_find_whole16(s, hay, needle).bits == 0);
    assert(rt_count_whole16(s, hay, needle) == 2);
    assert(rt_count_whole16(s, hay, NULL) == 8);
    assert(rt_contains_whole16(s, needle, hay, 0));
    assert(!rt_contains_whole16(s, needle, hay, 1));
    assert(rt_find_whole16(s, hay, left).reason == R_ABSENT);
    rt_catch(s, NULL);
    assert(!s->heap);
    /* Exercise the shared two-way pattern path above the short cutoff. */
    struct { size_t length; uint16_t units[80]; } long_text = {.length = 80}, long_pattern = {.length = 18};
    for (size_t j = 0; j < 80; ++j) long_text.units[j] = (uint16_t)(j % 2 ? 233 : 256);
    for (size_t j = 0; j < 18; ++j) long_pattern.units[j] = (uint16_t)(j % 2 ? 233 : 256);
    assert(rt_count_whole16(s, (unsigned char *)&long_text, (unsigned char *)&long_pattern) == 4);
    assert(rt_find_whole16(s, (unsigned char *)&long_text, (unsigned char *)&long_pattern).bits == 0);
    for (unsigned trial = 0; trial < 128; ++trial) {
        long_text.length = random_bits() % 80;
        long_pattern.length = random_bits() % 24;
        for (size_t j = 0; j < long_text.length; ++j)
            long_text.units[j] = (uint16_t)(255 + random_bits() % 4);
        for (size_t j = 0; j < long_pattern.length; ++j)
            long_pattern.units[j] = (uint16_t)(255 + random_bits() % 4);
        int64_t first = -1;
        size_t count = 0;
        if (!long_pattern.length) {
            first = 0;
            count = long_text.length + 1;
        } else {
            for (size_t at = 0; at + long_pattern.length <= long_text.length;) {
                if (!memcmp(long_text.units + at, long_pattern.units, 2 * long_pattern.length)) {
                    if (first < 0) first = (int64_t)at;
                    ++count;
                    at += long_pattern.length;
                } else ++at;
            }
        }
        unsigned char *h = (unsigned char *)&long_text, *p = (unsigned char *)&long_pattern;
        ScalarNumber found = rt_find_whole16(s, h, p);
        if (first < 0) {
            assert(found.reason == R_ABSENT);
            rt_catch(s, NULL);
        } else assert(!found.reason && found.bits == (uint64_t)first);
        assert(rt_count_whole16(s, h, p) == count);
        assert(rt_contains_whole16(s, p, h, 0) == (first >= 0));
    }
}

static void native_wide_joins(State *s) {
    unsigned char *a = NULL, *b = NULL, *out = NULL, *alias = NULL;
    static const unsigned char first[] = {0xc3, 0xa9, 0};
    static const unsigned char second[] = {0xf0, 0x90, 0x90, 0xa8};
    assert(rt_transcode_native(s, &a, first, sizeof(first), UTF16) == OK);
    assert(rt_transcode_native(s, &b, second, sizeof(second), UTF16) == OK);
    assert(rt_concat_whole16(s, &out, a, b) == OK);
    size_t units = whole_text_length(a) + whole_text_length(b);
    assert(whole_text_length(out) == units && units == 4);
    unsigned char expected[16];
    memcpy(expected, whole_text_chars(out), units * 2 + 2);
    assert(!memcmp(expected, whole_text_chars(a), whole_text_length(a) * 2));
    assert(!memcmp(expected + whole_text_length(a) * 2, whole_text_chars(b), whole_text_length(b) * 2));
    rt_copy_whole_text(&alias, &out);
    assert(rt_extend_whole16(s, &out, out) == OK);
    assert(whole_text_length(alias) == units && whole_text_length(out) == 2 * units);
    assert(!memcmp(whole_text_chars(out), expected, units * 2));
    assert(!memcmp(whole_text_chars(out) + units * 2, expected, units * 2 + 2));
    unsigned char *parts[] = {a, b, alias};
    assert(rt_join_whole16(s, &out, parts, 3 | WIDE_TEXT) == OK && whole_text_length(out) == 2 * units);
    assert(!memcmp(whole_text_chars(out), expected, units * 2));
    assert(!memcmp(whole_text_chars(out) + units * 2, expected, units * 2 + 2));
    assert(rt_join_whole16(s, &out, parts, 3 | WIDE_TEXT | GROW_TEXT) == OK && whole_text_length(out) == 4 * units);
    for (size_t j = 0; j < 4; ++j)
        assert(!memcmp(whole_text_chars(out) + j * units * 2, expected, units * 2));
    assert(!whole_text_chars(out)[8 * units] && !whole_text_chars(out)[8 * units + 1]);
    unsigned char *saved = out;
    size_t limit = *heap_limit(s), used = s->heap;
    *heap_limit(s) = used;
    assert(rt_concat_whole16(s, &out, a, b) == ERROR && s->problem == E_MEMORY);
    assert(out == saved && s->heap == used && whole_text_length(out) == 4 * units);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    rt_drop_whole_text(&out);
    rt_drop_whole_text(&alias);
    rt_drop_whole_text(&a);
    rt_drop_whole_text(&b);
    assert(!s->heap);
}

static void native_interpolation_parts(State *s) {
    static const unsigned char text[] = {'a', 0, 'b'};
    unsigned char types[] = {STR, I64, BOOL, F64};
    Value generic_parts[] = {bytes(text, sizeof(text)), number((uint64_t)-42), number(1),
                              number(bits_real(1.25))};
    uint64_t parts[] = {(uintptr_t)text, sizeof(text), (uint64_t)-42, 1, bits_real(1.25)};
    for (unsigned real = 0; real <= 1; ++real) {
        unsigned count = real ? 4 : 3;
        Value generic = {0};
        int status = real ? rt_format_parts(s, &generic, generic_parts, NULL, count, types) :
                            rt_format_parts_plain(s, &generic, generic_parts, NULL, count, types);
        assert(status == OK);
        unsigned char expected[48];
        size_t length = (size_t)generic.length, used = s->heap;
        assert(length < sizeof(expected));
        memcpy(expected, data(generic), length + 1);
        release(generic);
        assert(!s->heap);
        unsigned char *whole = NULL;
        status = real ? rt_format_native_parts(s, &whole, parts, count, types) :
                        rt_format_native_parts_plain(s, &whole, parts, count, types);
        assert(status == OK && whole_text_length(whole) == length && s->heap == used);
        assert(!memcmp(whole_text_chars(whole), expected, length + 1));
        unsigned char *saved = whole;
        size_t limit = *heap_limit(s);
        *heap_limit(s) = used;
        assert(rt_format_native_parts_plain(s, &whole, parts, 3, types) == ERROR && s->problem == E_MEMORY);
        assert(whole == saved && s->heap == used && !memcmp(whole_text_chars(whole), expected, length + 1));
        rt_catch(s, NULL);
        *heap_limit(s) = limit;
        uint64_t oversized[] = {0, (uint64_t)MAX_LENGTH + 1};
        assert(rt_format_native_parts_plain(s, &whole, oversized, 1, types) == ERROR && s->problem == E_MEMORY);
        assert(whole == saved && s->heap == used);
        rt_catch(s, NULL);
        rt_drop_whole_text(&whole);
        assert(!s->heap);
        status = real ? rt_unique_format_native_parts(s, &whole, parts, count, types) :
                        rt_unique_format_native_parts_plain(s, &whole, parts, count, types);
        assert(status == OK && whole_text_length(whole) == length && s->heap == used);
        assert(!memcmp(whole_text_chars(whole), expected, length + 1));
        whole_text_owner(whole)->references = 23; // Not part of the unique-owner contract.
        saved = whole;
        *heap_limit(s) = used;
        assert(rt_unique_format_native_parts_plain(s, &whole, parts, 3, types) == ERROR && s->problem == E_MEMORY);
        assert(whole == saved && s->heap == used && whole_text_owner(whole)->references == 23);
        assert(!memcmp(whole_text_chars(whole), expected, length + 1));
        rt_catch(s, NULL);
        *heap_limit(s) = limit;
        assert(rt_unique_format_native_parts_plain(s, &whole, oversized, 1, types) == ERROR && s->problem == E_MEMORY);
        assert(whole == saved && s->heap == used && whole_text_owner(whole)->references == 23);
        rt_catch(s, NULL);
        // Replacing the poisoned owner must reclaim it directly, not
        // inspect, decrement or retain an allocation reference count.
        status = real ? rt_unique_format_native_parts(s, &whole, parts, count, types) :
                        rt_unique_format_native_parts_plain(s, &whole, parts, count, types);
        assert(status == OK && whole_text_length(whole) == length && s->heap == used);
        assert(!memcmp(whole_text_chars(whole), expected, length + 1));
        whole_text_owner(whole)->references = 23;
        rt_drop_unique_whole_text(&whole);
        assert(!whole && !s->heap);
        unsigned char fixed[64], small[16];
        unsigned char *header = NULL;
        unsigned info = (4u << 16) | count;
        status = real ? rt_format_native_fixed(s, &header, parts, fixed, info, types) :
                        rt_format_native_fixed_plain(s, &header, parts, fixed, info, types);
        assert(status == OK && header == fixed && whole_text_length(header) == length && !s->heap);
        assert(!memcmp(whole_text_chars(header), expected, length + 1));
        assert(rt_format_native_fixed_plain(s, &header, parts, small, (1u << 16) | 3, types) == PANIC);
        assert(s->problem == P_STACK && header == fixed && !s->heap);
        rt_catch(s, NULL);
    }
}

static void scalar_whole_formats(State *s) {
    const Type types[] = {I64, U64, F64, F32, BOOL};
    for (unsigned t = 0; t < sizeof(types) / sizeof(*types); ++t) {
        Type type = types[t];
        for (unsigned j = 0; j < 256; ++j) {
            uint64_t bits = j == 0 ? 0 : j == 1 ? UINT64_MAX : j == 2 ? UINT64_C(1) << 63 : random_bits();
            if (type == BOOL) bits &= 1;
            if (type == F32) bits = bits_real((double)(float)real_bits(bits));
            Value input = number(bits), generic = {0};
            assert(rt_format(s, &generic, &input, NULL, type) == OK);
            size_t length = (size_t)generic.length, bytes_used = s->heap;
            unsigned char text[48] = {0}, *whole = NULL;
            assert(length < sizeof(text));
            memcpy(text, data(generic), length);
            release(generic);
            assert(!s->heap);
            int status = type == BOOL ? rt_format_whole_flag(s, &whole, bits) :
                         floating(type) ? rt_format_whole_float(s, &whole, bits, type == F32) :
                         rt_format_whole_integer(s, &whole, bits, !unsigned_type(type));
            assert(status == OK && s->heap == bytes_used);
            assert(whole_text_length(whole) == length && !memcmp(whole_text_chars(whole), text, length + 1));
            rt_drop_whole_text(&whole);
            assert(!s->heap);
        }
    }
    unsigned char *whole = NULL;
    assert(rt_format_whole_integer(s, &whole, 42, true) == OK);
    unsigned char *saved = whole;
    size_t used = s->heap, limit = *heap_limit(s);
    *heap_limit(s) = used;
    assert(rt_format_whole_integer(s, &whole, UINT64_MAX, false) == ERROR && s->problem == E_MEMORY);
    assert(whole == saved && whole_text_length(whole) == 2 && !memcmp(whole_text_chars(whole), "42", 3));
    assert(s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = limit;
    rt_drop_whole_text(&whole);
    assert(!s->heap);
}

static void native_repetitions(State *s) {
    static const unsigned char bytes[] = {'a', 0, 'b'};
    unsigned char *out = NULL, *alias = NULL;
    assert(rt_repeat_native(s, &out, bytes, 3, 3, I32 | REPEAT_NONUNIT) == OK);
    assert(whole_text_length(out) == 9 && !memcmp(whole_text_chars(out), "a\0ba\0ba\0b", 9));
    assert(!whole_text_chars(out)[9]);
    rt_copy_whole_text(&alias, &out);
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 9, 2, I32 | GROW_TEXT) == OK);
    assert(whole_text_length(out) == 18 && whole_text_length(alias) == 9);
    assert(!memcmp(whole_text_chars(out), whole_text_chars(alias), 9));
    assert(!memcmp(whole_text_chars(out) + 9, whole_text_chars(alias), 9));
    size_t prior = *heap_limit(s), used = s->heap;
    unsigned char *held = out;
    *heap_limit(s) = used;
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 18, 1, I32 | GROW_TEXT) == OK);
    assert(out == held && s->heap == used);
    unsigned char *unit = NULL;
    assert(rt_repeat_native(s, &unit, whole_text_chars(out), 18, 1, I32) == ERROR);
    assert(!unit && out == held && s->heap == used && reference_count(whole_text_owner(out)) == 1);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(rt_repeat_native(s, &unit, whole_text_chars(out), 18, 1, I32) == OK);
    assert(unit && unit != out && whole_text_length(unit) == 18);
    assert(!memcmp(whole_text_chars(unit), whole_text_chars(out), 19));
    assert(reference_count(whole_text_owner(out)) == 1);
    size_t both = s->heap;
    unsigned char *saved_unit = unit;
    *heap_limit(s) = both;
    assert(rt_repeat_native(s, &unit, whole_text_chars(out), 18, 1, I32) == ERROR);
    assert(unit == saved_unit && out == held && s->heap == both);
    rt_catch(s, NULL);
    rt_drop_whole_text(&unit);
    assert(s->heap == used && reference_count(whole_text_owner(out)) == 1);
    *heap_limit(s) = used;
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 18, MAX_LENGTH / 18, U64 | GROW_TEXT) == ERROR);
    assert(out == held && s->heap == used && whole_text_length(out) == 18 && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 18, UINT64_MAX, U64 | GROW_TEXT) == ERROR);
    assert(out == held && s->heap == used && whole_text_length(out) == 18 && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 18, (uint64_t)-1, I32 | GROW_TEXT) == OK);
    assert(!out && whole_text_length(alias) == 9);
    rt_drop_whole_text(&alias);
    assert(!s->heap);
    uint16_t wide[] = {0x61, 0xd83d, 0xde00};
    assert(rt_repeat_native(s, &out, (const unsigned char *)wide, 3, 2, U8 | WIDE_TEXT | REPEAT_NONUNIT) == OK);
    assert(whole_text_length(out) == 6 && !memcmp(whole_text_chars(out), wide, sizeof(wide)));
    assert(!memcmp(whole_text_chars(out) + sizeof(wide), wide, sizeof(wide)));
    assert(!whole_text_chars(out)[12] && !whole_text_chars(out)[13]);
    assert(rt_repeat_native(s, &unit, whole_text_chars(out), 6, 1, I32 | WIDE_TEXT) == OK);
    assert(unit && unit != out && whole_text_length(unit) == 6);
    assert(!memcmp(whole_text_chars(unit), whole_text_chars(out), 14));
    assert(reference_count(whole_text_owner(out)) == 1);
    assert(rt_repeat_native(s, &unit, NULL, 0, 1, I32 | WIDE_TEXT) == OK);
    assert(!unit && reference_count(whole_text_owner(out)) == 1);
    assert(rt_repeat_native(s, &out, whole_text_chars(out), 6, 0, I32 | WIDE_TEXT | GROW_TEXT) == OK);
    assert(!out && !s->heap);
}

static void unique_native_repetitions(State *s) {
    static const unsigned char source[] = {'a', 0, 'b'};
    unsigned char *text = NULL, *wide = NULL;
    size_t prior = *heap_limit(s), baseline = s->heap;
    assert(rt_unique_repeat_native(s, &text, source, 3, 2, I32 | REPEAT_NONUNIT) == OK);
    assert(whole_text_length(text) == 6 && !memcmp(whole_text_chars(text), "a\0ba\0b", 6));
    whole_text_owner(text)->references = 23;
    unsigned char *held = text;
    size_t used = s->heap;
    *heap_limit(s) = used;
    assert(rt_unique_repeat_native(s, &text, whole_text_chars(text), 6, 1, I32 | GROW_TEXT) == OK);
    assert(text == held && whole_text_owner(text)->references == 23 && s->heap == used);
    assert(rt_unique_repeat_native(s, &text, whole_text_chars(text), 6, UINT64_MAX, U64 | GROW_TEXT) == ERROR);
    assert(text == held && whole_text_length(text) == 6 && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    unsigned char *unit = NULL;
    assert(rt_unique_repeat_native(s, &unit, whole_text_chars(text), 6, 1, I32) == OK);
    assert(unit && unit != text && whole_text_length(unit) == 6);
    assert(!memcmp(whole_text_chars(unit), whole_text_chars(text), 7));
    assert(whole_text_owner(text)->references == 23);
    size_t both = s->heap;
    *heap_limit(s) = both;
    unsigned char *saved = unit;
    assert(rt_unique_repeat_native(s, &unit, whole_text_chars(text), 6, 1, I32) == ERROR);
    assert(unit == saved && text == held && s->heap == both && whole_text_owner(text)->references == 23);
    rt_catch(s, NULL);
    whole_text_owner(unit)->references = 17;
    rt_drop_unique_whole_text(&unit);
    assert(!unit && s->heap == used);
    *heap_limit(s) = prior;
    assert(rt_unique_repeat_native(s, &text, whole_text_chars(text), 6, 2, I32 | GROW_TEXT) == OK);
    assert(whole_text_length(text) == 12 && !memcmp(whole_text_chars(text), "a\0ba\0ba\0ba\0b", 12));
    whole_text_owner(text)->references = 23;
    assert(rt_unique_repeat_native(s, &text, whole_text_chars(text), 12, (uint64_t)-1, I32 | GROW_TEXT) == OK);
    assert(!text && s->heap == baseline);
    const unsigned char units[] = {0x41, 0, 0x3d, 0xd8, 0, 0xde};
    assert(rt_unique_repeat_native(s, &wide, units, 3, 2, I32 | WIDE_TEXT | REPEAT_NONUNIT) == OK);
    assert(whole_text_length(wide) == 6 && !memcmp(whole_text_chars(wide), units, 6));
    assert(!memcmp(whole_text_chars(wide) + 6, units, 6) && !whole_text_chars(wide)[12] && !whole_text_chars(wide)[13]);
    whole_text_owner(wide)->references = 23;
    assert(rt_unique_repeat_native(s, &wide, whole_text_chars(wide), 6, 2, I32 | WIDE_TEXT | GROW_TEXT) == OK);
    assert(whole_text_length(wide) == 12 && !memcmp(whole_text_chars(wide) + 18, units, 6));
    rt_drop_unique_whole_text(&wide);
    assert(!wide && s->heap == baseline);
}

static void unique_repetition_transfer(State *s) {
    unsigned char *src = NULL, *dst = NULL;
    size_t baseline = s->heap, limit = *heap_limit(s);
    assert(rt_unique_clone_native_text(s, &src, (const unsigned char *)"abc", 3) == OK);
    assert(rt_unique_clone_native_text(s, &dst, (const unsigned char *)"old", 3) == OK);
    unsigned char *held = src, *previous = dst;
    whole_text_owner(src)->references = 23;
    whole_text_owner(dst)->references = 17;
    size_t used = s->heap;
    *heap_limit(s) = used;
    assert(rt_move_repeat_native(s, &dst, &src, UINT64_MAX, U64) == ERROR);
    assert(src == held && dst == previous && s->heap == used);
    rt_catch(s, NULL);
    assert(rt_move_repeat_native(s, &dst, &src, 4096, I32) == ERROR);
    assert(src == held && dst == previous && s->heap == used && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(rt_move_repeat_native(s, &dst, &src, 1, I32) == OK);
    assert(!src && dst == held && whole_text_owner(dst)->references == 23 && s->heap < used);
    *heap_limit(s) = limit;
    assert(rt_unique_clone_native_text(s, &src, (const unsigned char *)"xy", 2) == OK);
    assert(rt_move_repeat_native(s, &dst, &src, 3, I32) == OK);
    assert(!src && whole_text_length(dst) == 6 && !memcmp(whole_text_chars(dst), "xyxyxy", 6));
    assert(rt_move_repeat_native(s, &dst, &src, 1, I32) == OK);
    assert(!src && !dst && s->heap == baseline);
    unsigned char wide[] = {0x41, 0, 0x3d, 0xd8, 0, 0xde};
    assert(rt_unique_clone_native_text16(s, &src, wide, 3) == OK);
    held = src;
    whole_text_owner(src)->references = 29;
    assert(rt_move_repeat_native(s, &dst, &src, 1, I32 | WIDE_TEXT) == OK);
    assert(!src && dst == held && whole_text_owner(dst)->references == 29);
    assert(whole_text_length(dst) == 3 && !memcmp(whole_text_chars(dst), wide, 6));
    rt_drop_unique_whole_text(&dst);
    assert(s->heap == baseline);
}

static void typed_view_lists(State *s) {
    Value text = {0}, separator = bytes(",", 1), limit = number(UINT64_MAX);
    Value index = number(0), item = {0};
    TextViewList list = {0}, alias = {0}, moved = {0};
    assert(!allocate_value(s, &text, 5, STR));
    memcpy(data(text), "a,,b,", 5);
    text.length = 5;
    PackedList borrowed = {0};
    assert(!rt_split_borrowed_view_list_header(s, &borrowed, text.owner->data,
                                              data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(borrowed.length == 4 && reference_count(text.owner) == 1);
    TextBytes first;
    memcpy(&first, borrowed.allocation->data, sizeof(first));
    assert(first.length == 1 && first.address == (uintptr_t)data(text));
    TextBytes extracted = {0};
    assert(!rt_get_borrowed_view_span(s, &extracted, &borrowed, 2, LIST | STR));
    assert(extracted.length == 1 && *(const unsigned char *)extracted.address == 'b');
    unsigned char *borrowed_join = NULL;
    assert(!rt_join_borrowed_view_list_header(s, &borrowed_join, &borrowed, data(separator), 1));
    assert(whole_text_length(borrowed_join) == 5 && !memcmp(whole_text_chars(borrowed_join), data(text), 5));
    rt_drop_whole_text(&borrowed_join);
    size_t join_baseline = s->heap, join_limit = *heap_limit(s);
    assert(!rt_unique_clone_native_text(s, &borrowed_join, (const unsigned char *)"old", 3));
    unsigned char *old_join = borrowed_join;
    whole_text_owner(old_join)->references = 17;
    size_t join_used = s->heap;
    *heap_limit(s) = join_used;
    assert(rt_join_unique_borrowed_view_list_header(s, &borrowed_join, &borrowed, data(separator), 1) == ERROR);
    assert(borrowed_join == old_join && s->heap == join_used && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    *heap_limit(s) = join_limit;
    assert(rt_join_unique_borrowed_view_list_header(s, &borrowed_join, &borrowed, data(separator), SIZE_MAX) == ERROR);
    assert(borrowed_join == old_join && s->heap == join_used && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(!rt_join_unique_borrowed_view_list_header(s, &borrowed_join, &borrowed, data(separator), 1));
    assert(whole_text_length(borrowed_join) == 5 && !memcmp(whole_text_chars(borrowed_join), data(text), 5));
    rt_drop_unique_whole_text(&borrowed_join);
    assert(s->heap == join_baseline && reference_count(text.owner) == 1);
    size_t borrowed_used = s->heap, borrowed_prior = *heap_limit(s);
    *heap_limit(s) = borrowed_used;
    Allocation *held_borrowed = borrowed.allocation;
    assert(rt_split_borrowed_view_list_header(s, &borrowed, text.owner->data, data(separator), 1, -1) == ERROR);
    assert(borrowed.allocation == held_borrowed && borrowed.length == 4 && s->heap == borrowed_used &&
           reference_count(text.owner) == 1 && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    *heap_limit(s) = borrowed_prior;
    rt_drop_packed(&borrowed);
    assert(reference_count(text.owner) == 1);
    PackedList unique[2] = {0};
    assert(!rt_split_unique_view_list_header(s, &unique[0], text.owner->data, data(separator), 1, -1));
    size_t unique_used = s->heap;
    Allocation *unique_array = unique[0].allocation;
    rt_move_unique_packed(&unique[1], &unique[0]);
    assert(!unique[0].allocation && unique[1].allocation == unique_array &&
           unique[1].length == 4 && s->heap == unique_used && reference_count(text.owner) == 1);
    *heap_limit(s) = unique_used;
    assert(rt_split_unique_view_list_header(s, &unique[1], text.owner->data, data(separator), 1, -1) == ERROR);
    assert(unique[1].allocation == unique_array && unique[1].length == 4 && s->heap == unique_used);
    rt_catch(s, NULL);
    *heap_limit(s) = borrowed_prior;
    rt_release_unique_packed_frame(unique, 2);
    assert(reference_count(text.owner) == 1 && s->heap < unique_used);
    // The worker callback is selected by the native result ABI, not by
    // inspecting reference counts or a generic value tag. Test transfer,
    // discarded output and a zero packet on failed worker completion.
    size_t transfer_baseline = s->heap;
    PackedList previous = {0}, returned = {0};
    assert(!rt_new_unique_packed(s, &previous, LIST | I32));
    assert(!rt_new_unique_packed(s, &returned, LIST | I32));
    assert(!rt_push_unique_packed(s, &previous, 7, LIST | I32));
    assert(!rt_push_unique_packed(s, &returned, 42, LIST | I32));
    uint64_t result_packet[2] = {(uintptr_t)returned.allocation, returned.length};
    Allocation *returned_owner = returned.allocation;
    returned = (PackedList){0};
    rt_thread_transfer_unique_list(&previous, result_packet);
    assert(!result_packet[0] && !result_packet[1] && previous.allocation == returned_owner && previous.length == 1);
    rt_thread_transfer_unique_list(NULL, result_packet);
    assert(!rt_new_unique_packed(s, &returned, LIST | I32));
    assert(!rt_push_unique_packed(s, &returned, 99, LIST | I32));
    result_packet[0] = (uintptr_t)returned.allocation;
    result_packet[1] = returned.length;
    returned = (PackedList){0};
    rt_thread_transfer_unique_list(NULL, result_packet);
    assert(!result_packet[0] && !result_packet[1] && previous.allocation == returned_owner);
    rt_drop_unique_packed(&previous);
    assert(s->heap == transfer_baseline);
    size_t literal_baseline = s->heap;
    PackedList literal_parts = {0};
    const unsigned char literal[] = "xa,b,cy";
    TextBytes literal_slice = {.address = (uintptr_t)(literal + 1), .length = 5};
    assert(!rt_split_unique_view_list_span(s, &literal_parts, &literal_slice, data(separator), 1, -1));
    assert(literal_parts.length == 3);
    assert(!rt_get_borrowed_view_span(s, &extracted, &literal_parts, 2, LIST | STR));
    assert(extracted.address == (uintptr_t)(literal + 5) && extracted.length == 1);
    size_t literal_used = s->heap;
    *heap_limit(s) = literal_used;
    Allocation *literal_array = literal_parts.allocation;
    assert(rt_split_unique_view_list_span(s, &literal_parts, &literal_slice, data(separator), 1, -1) == ERROR);
    assert(literal_parts.allocation == literal_array && literal_parts.length == 3 && s->heap == literal_used);
    rt_catch(s, NULL);
    *heap_limit(s) = borrowed_prior;
    rt_drop_unique_packed(&literal_parts);
    assert(s->heap == literal_baseline);
    unsigned char *local_source = NULL;
    assert(!rt_unique_clone_native_text(s, &local_source, literal, sizeof(literal) - 1));
    Allocation *local_owner = whole_text_owner(local_source);
    local_owner->references = 29;
    literal_slice.address = (uintptr_t)(whole_text_chars(local_source) + 1);
    assert(!rt_split_unique_view_list_span(s, &literal_parts, &literal_slice, data(separator), 1, -1));
    assert(!rt_get_borrowed_view_span(s, &extracted, &literal_parts, 2, LIST | STR));
    assert(extracted.address == (uintptr_t)(whole_text_chars(local_source) + 5));
    rt_drop_unique_packed(&literal_parts);
    assert(local_owner->references == 29 && *(const unsigned char *)extracted.address == 'c');
    rt_drop_unique_whole_text(&local_source);
    assert(s->heap == literal_baseline);
    const uint16_t literal_wide[] = {'x', 'a', 0x85, 'b', 'y'};
    TextBytes wide_slice = {.address = (uintptr_t)(literal_wide + 1), .length = 3};
    assert(!rt_lines_unique_view_list_span16(s, &literal_parts, &wide_slice));
    assert(literal_parts.length == 2);
    assert(!rt_get_borrowed_view_span(s, &extracted, &literal_parts, 1, LIST | UTF16));
    assert(extracted.address == (uintptr_t)(literal_wide + 3) && extracted.length == 1);
    rt_drop_unique_packed(&literal_parts);
    assert(!rt_lines_view_list_span_borrowed16(s, &list, &wide_slice));
    assert(list.length == 2);
    assert(!rt_get_view_list(s, &item, &list, 1, LIST | UTF16));
    assert(!item.owner && item.length == 1 && read_unit16(data(item)) == 'b');
    release(item);
    item = (Value){0};
    rt_drop_view_list(&list);
    assert(s->heap == literal_baseline);
    assert(!rt_split_view_list(s, &list, &text, data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(list.length == 4 && reference_count(text.owner) == 2);
    assert(!rt_split_view_list_header_owned(s, &list, text.owner->data, data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(list.length == 4 && reference_count(text.owner) == 2);
    rt_copy_view_list(&alias, &list);
    assert(reference_count(text.owner) == 2 && reference_count(list.allocation) == 2);
    index = number(2);
    TextBytes span = {0};
    assert(!rt_get_view_span(s, &span, &alias, index.bits, LIST | STR));
    assert(span.length == 1 && *(const unsigned char *)span.address == 'b' && reference_count(text.owner) == 2);
    assert(!rt_get_view_list(s, &item, &alias, index.bits, LIST | STR));
    assert(item.length == 1 && *data(item) == 'b' && reference_count(text.owner) == 3);
    rt_move_view_list(&moved, &alias);
    rt_drop_view_list(&list);
    assert(!alias.allocation && moved.length == 4 && reference_count(text.owner) == 3);
    index = number(UINT64_MAX);
    assert(!rt_get_view_list(s, &item, &moved, index.bits, LIST | STR | RELATIVE));
    assert(!item.length && reference_count(text.owner) == 3);
    assert(rt_get_view_list(s, &item, &moved, index.bits, LIST | STR) == PANIC && s->problem == P_INDEX);
    rt_catch(s, NULL);
    assert(!item.length);
    size_t used = s->heap, prior = *heap_limit(s);
    *heap_limit(s) = used;
    assert(rt_split_view_list(s, &moved, &text, data(separator), (size_t)separator.length, signed_bits(limit.bits)) == ERROR);
    assert(s->problem == E_MEMORY && moved.length == 4 && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    release(text);
    rt_drop_view_list(&moved);
    release(item);
    item = (Value){0};
    assert(!s->heap);

    struct { size_t length; unsigned char data[4]; } static_header = {4, {'a', ',', 'b', ','}};
    assert(!rt_split_view_list_header_static(s, &list, (const unsigned char *)&static_header, data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(list.length == 3);
    index = number(1);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | STR));
    assert(!item.owner && item.length == 1 && *data(item) == 'b');
    rt_drop_view_list(&list);
    assert(!s->heap);

    Value raw = bytes("a\r\nb\nc", 6);
    assert(!rt_lines_view_list(s, &list, &raw));
    assert(list.length == 3);
    index = number(1);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | STR));
    assert(item.length == 1 && *data(item) == 'b');
    Value unicode = bytes("a\xc2\x85" "b\xe2\x80\xa8" "c", 8);
    assert(!rt_lines_view_list8(s, &list, &unicode));
    assert(list.length == 3);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | UTF8));
    assert(item.length == 1 && *data(item) == 'b');
    const uint16_t wide_data[] = {'a', 0x85, 'b', 0x2028, 'c'};
    Value wide = {.bits = (uintptr_t)wide_data, .length = 5, .stride = 2};
    assert(!rt_lines_view_list16(s, &list, &wide));
    assert(list.length == 3);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | UTF16));
    assert(item.length == 1 && item.stride == 2 && read_unit16(data(item)) == 'b');
    rt_drop_view_list(&list);
    assert(!s->heap);
    assert(!rt_lines_view_list(s, &list, &(Value){0}));
    assert(!list.length && !list.allocation);
    assert(!rt_split_view_list(s, &list, &(Value){0}, data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(list.length == 1);
    rt_drop_view_list(&list);
    assert(!s->heap);

    const uint16_t wide_separator[] = {0x85};
    Value delimiter = {.bits = (uintptr_t)wide_separator, .length = 1, .stride = 2};
    limit = number(1);
    assert(!rt_split_view_list16(s, &list, &wide, data(delimiter), (size_t)delimiter.length, signed_bits(limit.bits)));
    assert(list.length == 2);
    index = number(1);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | UTF16));
    assert(item.length == 3 && read_unit16(data(item)) == 'b');
    Value joined = {0};
    assert(!rt_join_view_list16(s, &joined, &list, data(delimiter), (size_t)delimiter.length));
    assert(joined.length == 5 && joined.stride == 2 && !memcmp(data(joined), wide_data, sizeof(wide_data)));
    release(joined);
    unsigned char *joined_header = NULL;
    assert(!rt_join_view_list_header16(s, &joined_header, &list, data(delimiter), (size_t)delimiter.length));
    assert(whole_text_length(joined_header) == 5 && !memcmp(whole_text_chars(joined_header), wide_data, sizeof(wide_data)));
    assert(read_unit16(whole_text_chars(joined_header) + sizeof(wide_data)) == 0);
    used = s->heap;
    *heap_limit(s) = used;
    unsigned char *held = joined_header;
    assert(rt_join_view_list_header16(s, &joined_header, &list, data(delimiter), (size_t)delimiter.length) == ERROR);
    assert(joined_header == held && s->heap == used && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    rt_drop_whole_text(&joined_header);
    join_baseline = s->heap;
    assert(!rt_unique_clone_native_text16(s, &joined_header, (const unsigned char *)wide_data, 5));
    whole_text_owner(joined_header)->references = 23;
    held = joined_header;
    used = s->heap;
    *heap_limit(s) = used;
    assert(rt_join_unique_view_list_header16(s, &joined_header, &list, data(delimiter), 1) == ERROR);
    assert(joined_header == held && s->heap == used && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_join_unique_view_list_header16(s, &joined_header, &list, data(delimiter), 1));
    assert(whole_text_length(joined_header) == 5 && !memcmp(whole_text_chars(joined_header), wide_data, sizeof(wide_data)));
    assert(read_unit16(whole_text_chars(joined_header) + sizeof(wide_data)) == 0);
    rt_drop_unique_whole_text(&joined_header);
    assert(s->heap == join_baseline);
    Value empty = {0};
    assert(rt_split_view_list16(s, &list, &wide, data(empty), (size_t)empty.length, signed_bits(limit.bits)) == ERROR);
    assert(s->problem == E_SEPARATOR && list.length == 2);
    rt_catch(s, NULL);
    rt_drop_view_list(&list);

    size_t many = 20000;
    text = (Value){0};
    assert(!allocate_value(s, &text, many, STR));
    text.length = (int64_t)many;
    memset(data(text), ',', many);
    limit = number(UINT64_MAX);
    used = s->heap;
    *heap_limit(s) = used + 512;
    assert(rt_split_view_list(s, &list, &text, data(separator), (size_t)separator.length, signed_bits(limit.bits)) == ERROR);
    assert(s->problem == E_MEMORY && !list.allocation && s->heap == used && reference_count(text.owner) == 1);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_split_view_list(s, &list, &text, data(separator), (size_t)separator.length, signed_bits(limit.bits)));
    assert(list.length == many + 1 && direct_block(list.allocation) && reference_count(text.owner) == 2);
    index = number(many);
    assert(!rt_get_view_list(s, &item, &list, index.bits, LIST | STR) && !item.length);
    rt_drop_view_list(&list);
    release(item);
    release(text);
    assert(!s->heap);
}

static void whole_text_operations(State *s) {
    struct { size_t length; unsigned char bytes[3]; } one = {3, {'a', 0, 'b'}};
    struct { size_t length; unsigned char bytes[2]; } two = {2, {'c', 'd'}};
    unsigned char *out = NULL, *alias = NULL;
    assert(rt_concat_whole(s, &out, NULL, NULL) == OK && out && !whole_text_length(out) && s->heap);
    rt_drop_whole_text(&out);
    assert(!out && !s->heap);
    assert(rt_concat_whole(s, &out, (unsigned char *)&one, (unsigned char *)&two) == OK);
    assert(whole_text_length(out) == 5 && !memcmp(whole_text_chars(out), "a\0bcd", 5));
    rt_copy_whole_text(&alias, &out);
    assert(rt_extend_whole(s, &out, out) == OK);
    assert(whole_text_length(out) == 10 && !memcmp(whole_text_chars(out), "a\0bcda\0bcd", 10));
    assert(whole_text_length(alias) == 5 && !memcmp(whole_text_chars(alias), "a\0bcd", 5));
    assert(whole_text_chars(out)[10] == 0 && out != alias);
    size_t prior = *heap_limit(s), used = s->heap;
    unsigned char *held = out;
    *heap_limit(s) = used;
    assert(rt_concat_whole(s, &out, out, NULL) == ERROR && s->problem == E_MEMORY);
    assert(out == held && s->heap == used && whole_text_length(out) == 10);
    rt_catch(s, NULL);
    struct { size_t length; unsigned char bytes[1024]; } large = {.length = 1024};
    assert(rt_extend_whole(s, &out, (unsigned char *)&large) == ERROR && s->problem == E_MEMORY);
    assert(out == held && s->heap == used && whole_text_length(out) == 10);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(rt_concat_whole(s, &out, out, NULL) == OK && out != held);
    assert(whole_text_length(out) == 10 && !memcmp(whole_text_chars(out), "a\0bcda\0bcd", 10));
    rt_drop_whole_text(&alias);
    rt_drop_whole_text(&out);
    assert(!s->heap);
    size_t length = DIRECT_THRESHOLD + 200;
    assert(reserve_whole_text(s, &out, length, length));
    memcpy(out, &length, TEXT_PREFIX);
    memset(whole_text_chars(out), 42, length);
    whole_text_chars(out)[length] = 0;
    assert(rt_extend_whole(s, &out, out) == OK && whole_text_length(out) == length * 2);
    for (size_t i = 0; i < length * 2; ++i) assert(whole_text_chars(out)[i] == 42);
    assert(whole_text_chars(out)[length * 2] == 0);
    rt_drop_whole_text(&out);
    assert(!s->heap);
}

static void size_classes(State *s) {
    size_t last = 0;
    unsigned classes = 0;
    for (size_t n = 0; n < DIRECT_THRESHOLD - sizeof(Allocation) + 1; ++n) {
        size_t expected = block_bytes(n);
        assert(expected >= n + sizeof(Allocation));
        assert(expected >= last && !(expected % ALLOCATION_ALIGNMENT));
        if (expected == last) continue;
        Allocation *p = acquire(s, n);
        assert(p && !direct_block(p) && allocated_bytes(p) == expected);
        assert((uintptr_t)p->data % ALLOCATION_ALIGNMENT == 0);
        assert(s->heap == expected && payload_bytes(p) >= n);
        reclaim(p);
        assert(!s->heap);
        if (expected > 64) assert(4 * (expected - last) <= last);
        last = expected;
        ++classes;
    }
    assert(classes == CLASS_COUNT);
    assert(last == DIRECT_THRESHOLD);
    assert(block_bytes(SIZE_MAX) == SIZE_MAX);
}

static void page_churn(State *s) {
    enum { N = 513 };
    Allocation *pages[N];
    for (int round = 0; round < 6; ++round) {
        for (size_t i = 0; i < N; ++i) {
            pages[i] = acquire(s, 1024 + (i % 6) * 128);
            assert(pages[i] && pages[i]->references == 1);
            pages[i]->data[1023] = (unsigned char)i;
        }
        for (size_t i = 0; i < N; ++i) {
            size_t j = (i * 121) % N;
            assert(pages[j]->data[1023] == (unsigned char)j);
            reclaim(pages[j]);
        }
        assert(!s->heap);
    }
}

static void direct_growth(State *s) {
    const size_t initial = DIRECT_THRESHOLD + 200;
    const size_t wanted = 4 * initial;
    Allocation *p = acquire(s, initial);
    assert(p && direct_block(p));
    size_t before = s->mapped;
    assert(allocated_bytes(p) == block_bytes(initial));
    for (size_t i = 0; i < initial; ++i) p->data[i] = (unsigned char)(i >> 4);
    s->limit = block_bytes(wanted) - 1;
    assert(!grow_direct(s, p, wanted));
    assert(s->heap == block_bytes(initial) && s->mapped == before);
    s->limit = block_bytes(wanted);
    ++p->references;
    assert(!grow_direct(s, p, wanted));
    --p->references;
    p = grow_direct(s, p, wanted);
    assert(p && p->references == 1 && payload_bytes(p) >= wanted);
    assert(s->heap == block_bytes(wanted) && s->mapped == before + s->heap - block_bytes(initial));
    for (size_t i = 0; i < initial; ++i) assert(p->data[i] == (unsigned char)(i >> 4));
    p->data[wanted - 1] = 42;
    reclaim(p);
    assert(!s->heap);
    s->limit = MAX_HEAP;
}

static void stack_packs(State *s) {
    _Alignas(16) unsigned char storage[64 * SLOT_SIZE + 16];
    for (Type t = BOOL; t <= F64; ++t) {
        Value cells[64], packed = {0}, mixed = {0};
        size_t width = element_bytes(t);
        uint64_t info = (UINT64_C(64) << 32) | (64 << 8) | t | LIST;
        for (unsigned i = 0; i < 64; ++i) {
            uint64_t bits = t == BOOL ? i % 2 : integer(t) ? normalize(t, (uint64_t)((int)i - 32)) :
                            bits_real((double)i / 4);
            cells[i] = number(bits);
        }
        memset(storage, 0xa5, sizeof(storage));
        assert(!rt_stack_args(s, &packed, cells, storage, info, 0));
        assert(!packed.owner && data(packed) == storage && packed.length == 64 && packed.stride == (int64_t)width);
        for (unsigned i = 0; i < 64; ++i) assert(list_value(packed, i, t).bits == cells[i].bits);
        assert(storage[64 * width] == 0xa5 && !s->heap);
        Value view = packed;
        view.bits += 16 * width;
        view.length = 8;
        Value inputs[] = {cells[3], view, cells[2], view};
        info = (UINT64_C(18) << 32) | (4 << 8) | t | LIST;
        unsigned char *other = storage + 64 * width;
        assert(!rt_stack_args(s, &mixed, inputs, other, info, 10));
        assert(!mixed.owner && mixed.length == 18 && mixed.stride == packed.stride && !s->heap);
        for (int i = 0; i < 18; ++i) {
            int index = i % 9 ? 15 + i % 9 : i ? 2 : 3;
            assert(list_value(mixed, i, t).bits == cells[index].bits);
        }
        assert(other[18 * width] == 0xa5);
        Value failed = number(137);
        assert(rt_stack_args(s, &failed, inputs, other, info - (UINT64_C(1) << 32), 10));
        assert(s->problem == P_STACK && failed.bits == 137 && other[18 * width] == 0xa5);
        rt_catch(s, NULL);
        inputs[1].length = -1;
        assert(rt_stack_args(s, &failed, inputs, other, info, 10));
        assert(s->problem == P_STACK && failed.bits == 137);
        rt_catch(s, NULL);
    }
    Value text = {0}, borrowed = {0}, owned = {0};
    assert(!allocate_value(s, &text, 2, STR));
    text.length = 2;
    memcpy(data(text), "ok", 2);
    Value inputs[] = {text, text, text};
    uint64_t info = (UINT64_C(3) << 32) | (3 << 8) | STR | LIST;
    assert(!rt_stack_args(s, &borrowed, inputs, storage, info, 0));
    assert(!borrowed.owner && item(borrowed, 2)->owner == text.owner);
    assert(!duplicate(s, &owned, borrowed, 3, STR | LIST));
    release(borrowed);
    release(text);
    memset(storage, 0, sizeof(storage));
    for (int j = 0; j < 3; ++j) assert(!memcmp(data(*item(owned, j)), "ok", 2));
    release(owned);
    assert(!s->heap);
}

static void fixed_arrays(State *s) {
    _Alignas(ALLOCATION_ALIGNMENT) unsigned char storage[1024];
    memset(storage, 0xa5, sizeof(storage));
    memset(storage, 0, ALLOCATION_ALIGNMENT);
    Value result = {0}, target = {0};
    for (Type t = BOOL; t <= F64; ++t) {
        unsigned width = element_bytes(t);
        uint64_t info = (UINT64_C(17) << 32) | (ARRAY_ZERO << 8) | LIST | t;
        size_t end = ALLOCATION_ALIGNMENT + 17 * width;
        storage[end] = 0xa5;
        assert(!rt_array(s, &result, NULL, storage, info, NULL));
        assert(result.owner && result.owner->extent == (STACK_ALLOCATION | (17 * width)));
        assert(data(result) == storage + ALLOCATION_ALIGNMENT && result.length == 17 && result.stride == width);
        assert(!allocated_bytes(result.owner) && !direct_block(result.owner) && !allocation_region(result.owner));
        assert(!s->heap && storage[end] == 0xa5);
        for (int j = 0; j < 17; ++j) assert(!list_value(result, j, t).bits);
        assert(rt_array(s, &target, NULL, storage, info, NULL) == PANIC);
        assert(!target.owner && s->problem == P_STACK);
        rt_catch(s, NULL);
#ifdef QS_THREADS
        assert(!publish_value(result));
#endif
        Value prior = retain(result), index = number(16), x = number(floating(t) ? bits_real(1.0) : 1);
        assert(!rt_set(s, &result, &x, &index, t | LIST));
        assert(result.owner != prior.owner && s->heap && storage[end] == 0xa5);
        assert(!list_value(prior, 16, t).bits && list_value(result, 16, t).bits == x.bits);
        replace(&result, (Value){0});
        release(prior);
        assert(!s->heap);
        Value cells[] = {x, number(0), x};
        info = (UINT64_C(3) << 32) | (ARRAY_VALUES << 8) | LIST | t;
        assert(!rt_array(s, &result, cells, storage, info, NULL));
        assert(!rt_array(s, &target, cells, NULL, info | PACK_OWNED, NULL));
        assert(result.length == 3 && target.length == 3 && result.stride == width && target.stride == width);
        assert(!memcmp(data(result), data(target), 3 * width));
        for (int j = 0; j < 3; ++j) assert(list_value(target, j, t).bits == cells[j].bits);
        uint64_t words[] = {x.bits, 0, x.bits};
        PackedList packed = {0};
        assert(!rt_array_unique_packed(s, &packed, words, info | PACK_OWNED));
        assert(packed.length == 3 && !memcmp(packed_data(&packed), data(target), 3 * width));
        Allocation *first = packed.allocation;
        size_t previous_limit = *heap_limit(s), previous_heap = s->heap;
        *heap_limit(s) = previous_heap;
        assert(rt_array_unique_packed(s, &packed, words, info | PACK_OWNED) == ERROR);
        assert(s->problem == E_MEMORY && packed.allocation == first && packed.length == 3 &&
               s->heap == previous_heap && !memcmp(packed_data(&packed), data(target), 3 * width));
        rt_catch(s, NULL);
        *heap_limit(s) = previous_limit;
        assert(!rt_array_unique_packed(s, &packed, NULL,
            (UINT64_C(17) << 32) | (ARRAY_ZERO << 8) | LIST | t | PACK_OWNED));
        assert(packed.length == 17);
        for (unsigned j = 0; j < 17 * width; ++j) assert(!packed_data(&packed)[j]);
        rt_drop_unique_packed(&packed);
        replace(&target, (Value){0});
        replace(&result, (Value){0});
        assert(!s->heap);
    }
    uint64_t oversized = (UINT64_C(65) << 32) | (ARRAY_VALUES << 8) | LIST | U8;
    assert(rt_array(s, &result, &target, storage, oversized, NULL) == PANIC);
    assert(!result.owner && s->problem == P_STACK);
    rt_catch(s, NULL);
    Value input = literal("abcdef");
    uint64_t info = (UINT64_C(4) << 32) | (ARRAY_CHARS << 8) | LIST | U8;
    assert(rt_array(s, &result, &input, storage, info, NULL) == PANIC);
    assert(!result.owner && s->problem == P_INDEX);
    rt_catch(s, NULL);
    input=literal("fdb");
    assert(!rt_array(s, &result, &input, storage, info, NULL));
    assert(!memcmp(data(result), "fdb", 4) && result.length == 4);
    info = (UINT64_C(4) << 32) | (ARRAY_COPY << 8) | LIST | U8 | PACK_OWNED;
    assert(!rt_array(s, &target, &result, NULL, info, NULL));
    replace(&result, (Value){0});
    memset(storage, 0, sizeof(storage));
    assert(!memcmp(data(target), "fdb", 4) && target.length == 4 && allocated_bytes(target.owner));
    replace(&target, (Value){0});
    info = (UINT64_C(6) << 32) | (ARRAY_TEXT << 8) | STR;
    assert(!rt_array(s, &result, &input, storage, info, NULL));
    size_t length;
    memcpy(&length, data(result) - TEXT_PREFIX, TEXT_PREFIX);
    assert(length == 3 && result.length == 3 && !memcmp(data(result), "fdb", 4));
    replace(&result, (Value){0});
    uint16_t units[] = {0x41, 0x1234, 0xd83d, 0xde00};
    input = (Value){.bits = (uintptr_t)units, .length = 4, .stride = 2};
    info = (UINT64_C(6) << 32) | (ARRAY_TEXT << 8) | UTF16;
    assert(!rt_array(s, &result, &input, storage, info, NULL));
    assert(!memcmp(data(result), units, sizeof(units)) && read_unit16(data(result) + sizeof(units)) == 0);
    replace(&result, (Value){0});
    assert(!allocate_value(s, &target, 3, STR));
    target.length = 3;
    memcpy(data(target), "abc", 4);
    info = (UINT64_C(3) << 32) | (ARRAY_ELEMENTS << 8) | LIST | STR;
    assert(!rt_array(s, &result, NULL, storage, info, NULL));
    for (int j = 0; j < 3; ++j) assert(!rt_append(s, &result, &target, NULL, LIST | STR));
    assert(managed_count(result.owner) == 3 && reference_count(target.owner) == 4);
    replace(&result, (Value){0});
    assert(reference_count(target.owner) == 1);
    release(target);
    assert(!s->heap);
}

static void unique_whole_strings(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    unsigned char *a = NULL, *b = NULL, *wide = NULL;
    assert(!rt_unique_clone_native_text(s, &a, (const unsigned char *)"abc", 3));
    Allocation *owner = whole_text_owner(a);
    owner->references = 23; // This word is not part of the unique owner contract.
    rt_move_unique_whole_text(&b, &a);
    assert(!a && whole_text_owner(b) == owner && owner->references == 23);
    assert(!rt_unique_extend_whole(s, &b, b));
    assert(whole_text_length(b) == 6 && !memcmp(whole_text_chars(b), "abcabc", 6));
    assert(!rt_unique_concat_whole(s, &a, b, b));
    assert(whole_text_length(a) == 12 && !memcmp(whole_text_chars(a), "abcabcabcabc", 12));
    assert(!rt_unique_format_whole_integer(s, &a, 0, true));
    assert(whole_text_length(a) == 1 && whole_text_chars(a)[0] == '0');
    const unsigned char units[] = {0x41, 0, 0x3d, 0xd8, 0x00, 0xde};
    assert(!rt_unique_clone_native_text16(s, &wide, units, 3));
    assert(!rt_unique_extend_self16(s, &wide, wide));
    assert(whole_text_length(wide) == 6 && !memcmp(whole_text_chars(wide)+6, units, 6));
    struct { size_t length; unsigned char text[4096]; } suffix = {.length = 4096};
    unsigned char *old = b;
    size_t used = s->heap;
    *heap_limit(s) = used;
    assert(rt_unique_extend_whole(s, &b, (unsigned char *)&suffix) == ERROR && s->problem == E_MEMORY);
    assert(b == old && whole_text_length(b) == 6 && !memcmp(whole_text_chars(b), "abcabc", 6) && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    rt_drop_unique_whole_text(&a);
    unsigned char *frame[] = {b, wide};
    rt_release_unique_whole_frame(frame, 2);
    assert(s->heap == baseline);
    // Direct growth does not consult a reference count for the compiler's
    // unique lane, including when the allocator can remap in place.
    unsigned char *direct_text = NULL;
    size_t length = 160000;
    assert(reserve_unique_whole_text(s, &direct_text, length, MAX_LENGTH));
    memcpy(direct_text, &length, TEXT_PREFIX);
    memset(whole_text_chars(direct_text), 'x', length);
    whole_text_chars(direct_text)[length] = 0;
    assert(direct_block(whole_text_owner(direct_text)));
    whole_text_owner(direct_text)->references = 17;
    unsigned char *direct_old = direct_text;
    size_t direct_used = s->heap;
    *heap_limit(s) = direct_used;
    assert(rt_unique_extend_self(s, &direct_text, direct_text) == ERROR && s->problem == E_MEMORY);
    assert(direct_text == direct_old && whole_text_length(direct_text) == length &&
           whole_text_chars(direct_text)[length - 1] == 'x' && s->heap == direct_used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_unique_extend_self(s, &direct_text, direct_text));
    assert(whole_text_length(direct_text) == 2 * length &&
           whole_text_chars(direct_text)[2 * length - 1] == 'x');
    rt_drop_unique_whole_text(&direct_text);
    assert(s->heap == baseline);
}

static void unique_header_lists(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    PackedList lists[2] = {{0}};
    unsigned char *a = NULL, *b = NULL, *joined = NULL;
    assert(!rt_unique_clone_native_text(s, &a, (const unsigned char *)"first", 5));
    unsigned char *first = a;
    whole_text_owner(first)->references = 37;
    assert(!rt_new_header_list(s, &lists[0], 1));
    assert(!rt_push_header_list(s, &lists[0], &a) && !a && lists[0].length == 1);
    unsigned char *cell;
    memcpy(&cell, lists[0].allocation->data, sizeof(cell));
    assert(cell == first && whole_text_owner(first)->references == 37);
    uint32_t index;
    assert(scalar_mutation_index((uint32_t)lists[0].length, 0, false, false, &index) && index == 0);
    assert(scalar_mutation_index((uint32_t)lists[0].length, UINT64_MAX, true, false, &index) && index == 0);
    assert(whole_text_owner(first)->references == 37);
    assert(!scalar_mutation_index((uint32_t)lists[0].length, 1, false, false, &index));
    assert(!scalar_mutation_index((uint32_t)lists[0].length, UINT64_MAX, false, false, &index));
    assert(!rt_unique_clone_native_text(s, &b, (const unsigned char *)"last", 4));
    size_t capacity = payload_bytes(lists[0].allocation) / sizeof(cell);
    while (lists[0].length < capacity) assert(!rt_push_header_list(s, &lists[0], &a));
    size_t used = s->heap;
    Allocation *owner = lists[0].allocation;
    *heap_limit(s) = used;
    assert(rt_push_header_list(s, &lists[0], &b) == ERROR && s->problem == E_MEMORY);
    assert(b && lists[0].allocation == owner && lists[0].length == capacity && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_push_header_list(s, &lists[0], &b) && !b);
    rt_move_header_list(&lists[1], &lists[0]);
    assert(!lists[0].allocation && lists[1].length == capacity + 1);
    assert(!rt_join_unique_header_list(s, &joined, &lists[1], (const unsigned char *)",", 1));
    assert(whole_text_length(joined) == 9 + capacity);
    assert(!memcmp(whole_text_chars(joined), "first,", 6));
    assert(!memcmp(whole_text_chars(joined) + whole_text_length(joined)-4, "last", 4));
    rt_drop_unique_whole_text(&joined);
    rt_release_header_list_frame(lists, 2);
    assert(s->heap == baseline);
    PackedList wide = {0};
    const unsigned char units[] = {0x41, 0, 0x3d, 0xd8, 0x00, 0xde};
    assert(!rt_unique_clone_native_text16(s, &a, units, 3));
    assert(!rt_push_header_list(s, &wide, &a));
    assert(!rt_push_header_list(s, &wide, &a));
    const unsigned char separator[] = {0x2c, 0};
    assert(!rt_join_unique_header_list16(s, &joined, &wide, separator, 1));
    assert(whole_text_length(joined) == 4 && !memcmp(whole_text_chars(joined), units, 6));
    assert(read_unit16(whole_text_chars(joined)+6) == ',');
    rt_drop_unique_whole_text(&joined);
    assert(!rt_format_unique_header_list16(s,&joined,&wide));
    static const unsigned char rendered_wide[] = {'[','A',0xf0,0x9f,0x98,0x80,',',' ',']'};
    assert(whole_text_length(joined)==sizeof(rendered_wide) && !memcmp(whole_text_chars(joined),rendered_wide,sizeof(rendered_wide)));
    rt_drop_unique_whole_text(&joined);
    PackedList cloned = {0};
    assert(!rt_unique_clone_native_text16(s, &a, separator, 1));
    unsigned char *old = a, *wide_source[2], *wide_copy[2];
    assert(!rt_push_header_list(s, &cloned, &a));
    memcpy(wide_source, wide.allocation->data, sizeof(wide_source));
    assert(wide_source[0] && !wide_source[1]);
    size_t clone_used = s->heap;
    *heap_limit(s) = clone_used;
    assert(rt_clone_header_list(s, &cloned, &wide, 2) == ERROR && s->problem == E_MEMORY);
    memcpy(&cell, cloned.allocation->data, sizeof(cell));
    assert(cell == old && cloned.length == 1 && wide.length == 2 && s->heap == clone_used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_clone_header_list(s, &cloned, &wide, 2));
    memcpy(wide_copy, cloned.allocation->data, sizeof(wide_copy));
    assert(cloned.length == 2 && wide_copy[0] != wide_source[0] && !wide_copy[1]);
    assert(whole_text_length(wide_copy[0]) == 3 &&
           !memcmp(whole_text_chars(wide_copy[0]), units, 6) &&
           !read_unit16(whole_text_chars(wide_copy[0])+6));
    whole_text_chars(wide_copy[0])[0] = 'B';
    assert(whole_text_chars(wide_source[0])[0] == 'A');
    PackedList empty = {0};
    assert(!rt_clone_header_list(s, &cloned, &empty, 2) && !cloned.allocation && !cloned.length);
    rt_drop_header_list(&wide);
    assert(s->heap == baseline);
    PackedList static_list = {0};
    struct { size_t length; unsigned char text[4]; } fixed = {3, "abc"};
    assert(!rt_new_static_header_list(s, &static_list, 0));
    assert(!rt_push_static_header_list(s, &static_list, (unsigned char *)&fixed));
    assert(!rt_push_static_header_list(s, &static_list, (unsigned char *)&fixed));
    ScalarNumber index_result = rt_find_header_list_span(s, &static_list, (const unsigned char *)"abc", 3);
    assert(!index_result.reason && !index_result.bits);
    assert(rt_count_header_list_span(s, &static_list, (const unsigned char *)"abc", 3) == 2);
    assert(rt_contains_header_list_span(s, &static_list, (const unsigned char *)"abc", 3, 0));
    assert(rt_contains_header_list_span(s, &static_list, (const unsigned char *)"x", 1, 1u << 16));
    assert(rt_find_header_list_span(s, &static_list, (const unsigned char *)"x", 1).reason == R_ABSENT);
    rt_catch(s, NULL);
    assert(!rt_join_unique_header_list(s, &joined, &static_list, (const unsigned char *)"|", 1));
    assert(whole_text_length(joined) == 7 && !memcmp(whole_text_chars(joined), "abc|abc", 7));
    rt_drop_unique_whole_text(&joined);
    rt_drop_unique_packed(&static_list);
    assert(s->heap == baseline);

    // Fixed literal position is compiler metadata, not an owner bit
    // in the list. Exercise partial construction and replacement under
    // a bounded heap using the real unique allocator.
    for (unsigned length=0;length<=3;++length) {
        PackedList mixed={0}, destination={0};
        assert(!rt_new_header_list_except(s,&mixed,3,1));
        for (unsigned j=0;j<length;++j) {
            if (j==1) assert(!rt_push_static_header_list(s,&mixed,(unsigned char *)&fixed));
            else {
                assert(!rt_unique_clone_native_text(s,&a,(const unsigned char *)"own",3));
                whole_text_owner(a)->references=49;
                assert(!rt_push_header_list(s,&mixed,&a) && !a);
            }
        }
        size_t live=s->heap;
        Allocation *held_mixed=mixed.allocation;
        *heap_limit(s)=live;
        assert(rt_new_header_list_except(s,&mixed,4,1)==ERROR && s->problem==E_MEMORY);
        assert(mixed.allocation==held_mixed && mixed.length==length && s->heap==live);
        rt_catch(s,NULL);
        *heap_limit(s)=prior;
        uint64_t packet[]={(uintptr_t)mixed.allocation,mixed.length};
        mixed=(PackedList){0};
        rt_transfer_header_result_except_1(&destination,packet);
        assert(!packet[0] && !packet[1] && !mixed.allocation && !mixed.length && destination.length==length);
        if (length>1) {
            memcpy(&cell,destination.allocation->data+sizeof(cell),sizeof(cell));
            assert(cell==(unsigned char *)&fixed);
        }
        if (length==3) {
            assert(!rt_format_unique_header_list(s,&joined,&destination));
            assert(whole_text_length(joined)==15 && !memcmp(whole_text_chars(joined),"[own, abc, own]",15));
            rt_drop_unique_whole_text(&joined);
        }
        packet[0]=(uintptr_t)destination.allocation; packet[1]=destination.length;
        destination=(PackedList){0};
        rt_transfer_header_result_except_1(NULL,packet);
        assert(!packet[0] && !packet[1] && s->heap==baseline);
    }

    // A range snapshot shares only the statically selected immortal
    // header, clones owned text, and preserves its prior destination on
    // failure after any prefix of the new allocation.
    PackedList mixed={0}, snapshot={0};
    assert(!rt_new_header_list_except(s,&mixed,3,1));
    assert(!rt_unique_clone_native_text(s,&a,(const unsigned char *)"one",3));
    assert(!rt_push_header_list(s,&mixed,&a));
    assert(!rt_push_static_header_list(s,&mixed,(unsigned char *)&fixed));
    assert(!rt_unique_clone_native_text(s,&a,(const unsigned char *)"two",3));
    assert(!rt_push_header_list(s,&mixed,&a));
    int64_t all[]={0,0}, tail[]={1,0}, head[]={0,1}, none[]={3,3};
    unsigned both=2u|(2u<<8);
    assert(!rt_snapshot_owned_headers(s,&snapshot,&mixed,all,LIST|STR|OMIT_START|OMIT_END,both));
    unsigned char *original_headers[3], *copied_headers[3];
    memcpy(original_headers,mixed.allocation->data,sizeof(original_headers));
    memcpy(copied_headers,snapshot.allocation->data,sizeof(copied_headers));
    assert(copied_headers[0]!=original_headers[0] && copied_headers[1]==original_headers[1] &&
           copied_headers[2]!=original_headers[2]);
    whole_text_chars(copied_headers[0])[0]='X';
    assert(whole_text_chars(original_headers[0])[0]=='o');
    size_t held_heap=s->heap;
    Allocation *held_snapshot=snapshot.allocation;
    for (unsigned stage=0;stage<3;++stage) {
        size_t extra=stage ? allocated_bytes(snapshot.allocation) : 0;
        if (stage==2) extra+=allocated_bytes(whole_text_owner(copied_headers[0]));
        *heap_limit(s)=held_heap+extra;
        assert(rt_snapshot_owned_headers(s,&snapshot,&mixed,all,LIST|STR|OMIT_START|OMIT_END,both)==ERROR);
        assert(s->problem==E_MEMORY && s->heap==held_heap && snapshot.allocation==held_snapshot &&
               snapshot.length==3 && mixed.length==3);
        rt_catch(s,NULL);
    }
    *heap_limit(s)=prior;
    rt_drop_header_list_except(&snapshot,1);
    assert(!rt_snapshot_owned_headers(s,&snapshot,&mixed,tail,LIST|STR|OMIT_END,2u|(1u<<8)));
    assert(snapshot.length==2);
    memcpy(copied_headers,snapshot.allocation->data,2*sizeof(cell));
    assert(copied_headers[0]==original_headers[1] && copied_headers[1]!=original_headers[2]);
    rt_drop_header_list_except(&snapshot,0);
    assert(!rt_snapshot_owned_headers(s,&snapshot,&mixed,head,LIST|STR|OMIT_START,2u));
    assert(snapshot.length==1);
    memcpy(&cell,snapshot.allocation->data,sizeof(cell));
    assert(cell!=original_headers[0] && whole_text_length(cell)==3);
    assert(!rt_snapshot_owned_headers(s,&snapshot,&mixed,none,LIST|STR,2u));
    assert(!snapshot.allocation && !snapshot.length);
    rt_drop_header_list_except(&mixed,1);
    assert(!rt_new_static_header_list(s,&mixed,2));
    assert(!rt_push_static_header_list(s,&mixed,(unsigned char *)&fixed));
    assert(!rt_push_static_header_list(s,&mixed,(unsigned char *)&fixed));
    assert(!rt_snapshot_static_headers(s,&snapshot,&mixed,tail,LIST|STR|OMIT_END));
    assert(snapshot.length==1);
    memcpy(&cell,snapshot.allocation->data,sizeof(cell));
    assert(cell==(unsigned char *)&fixed);
    rt_drop_unique_packed(&mixed);
    rt_drop_unique_packed(&snapshot);
    assert(s->heap==baseline);

    _Alignas(RowLayout) unsigned char nested_metadata[sizeof(RowLayout)+sizeof(RowColumn)+sizeof(RowLeaf)]={0};
    RowLayout *nested=(RowLayout *)(void *)nested_metadata;
    *nested=(RowLayout){.block=1,.pitch=16,.count=1,.slots=1,.quantum=8};
    nested->columns[0]=(RowColumn){0,16,0,1,8};
    RowLeaf *child_leaf=(RowLeaf *)(void *)(nested->columns+1);
    *child_leaf=(RowLeaf){U64,0,0,NATIVE_ROW_HEADER_OWNER|NATIVE_ROW_CHILD_HEADER|
        NATIVE_CHILD_HEADER_STATIC|(NATIVE_CHILD_HEADER_OWNED<<8)|(1u<<16)};
    PackedList nested_words={0},nested_copy={0},child={0};
    assert(!rt_new_nested_header_rows(s,&nested_words,nested,2));
    assert(!rt_unique_clone_native_text(s,&a,(const unsigned char *)"abc",3));
    assert(!rt_push_header_list(s,&child,&a));
    assert(!rt_push_nested_list(s,&nested_words,&child) && !child.allocation && !child.length);
    assert(!rt_push_static_header_list(s,&child,(unsigned char *)&fixed));
    assert(!rt_push_nested_list(s,&nested_words,&child) && !child.allocation && !child.length);
    assert(!rt_clone_nested_header_rows(s,&nested_copy,&nested_words,nested));
    PackedList originals[2],copies[2];
    memcpy(originals,nested_words.allocation->data,sizeof(originals));
    memcpy(copies,nested_copy.allocation->data,sizeof(copies));
    for (unsigned j=0;j<2;++j) {
        unsigned char *from,*to;
        assert(originals[j].allocation!=copies[j].allocation && originals[j].length==copies[j].length);
        memcpy(&from,originals[j].allocation->data,sizeof(from));
        memcpy(&to,copies[j].allocation->data,sizeof(to));
        assert((from==to)==(j==1));
        if (!j) { whole_text_chars(to)[0]='X';assert(whole_text_chars(from)[0]=='a'); }
    }
    held_heap=s->heap;
    Allocation *nested_before=nested_copy.allocation;
    *heap_limit(s)=held_heap;
    assert(rt_clone_nested_header_rows(s,&nested_copy,&nested_words,nested)==ERROR &&
        nested_copy.allocation==nested_before && s->heap==held_heap);
    rt_catch(s,NULL);
    *heap_limit(s)=held_heap+allocated_bytes(nested_copy.allocation)+allocated_bytes(copies[0].allocation);
    assert(rt_clone_nested_header_rows(s,&nested_copy,&nested_words,nested)==ERROR &&
        nested_copy.allocation==nested_before && s->heap==held_heap);
    rt_catch(s,NULL);
    *heap_limit(s)=prior;
    rt_drop_nested_header_rows(&nested_words,nested);
    rt_drop_nested_header_rows(&nested_copy,nested);
    assert(s->heap==baseline);

    PackedList updated = {0};
    assert(!rt_new_header_list(s, &updated, 2));
    assert(!rt_unique_clone_native_text(s, &a, (const unsigned char *)"old", 3));
    whole_text_owner(a)->references = 37;
    assert(!rt_push_header_list(s, &updated, &a));
    assert(!rt_unique_clone_native_text(s, &b, (const unsigned char *)"new", 3));
    whole_text_owner(b)->references = 41;
    unsigned char *held = b;
    size_t before = s->heap;
    assert(rt_set_header_list(s, &updated, &b, 4, 0) == PANIC);
    assert(b == held && s->heap == before && s->problem == P_INDEX);
    rt_catch(s, NULL);
    assert(!rt_set_header_list(s, &updated, &b, UINT64_MAX, RELATIVE) && !b);
    memcpy(&cell, updated.allocation->data, sizeof(cell));
    assert(cell == held && whole_text_owner(held)->references == 41);
    assert(!rt_unique_clone_native_text(s, &a, (const unsigned char *)"second", 6));
    unsigned char *second = a;
    whole_text_owner(second)->references = 47;
    assert(!rt_push_header_list(s, &updated, &a) && !a);
    assert(!rt_remove_header_list(s, &updated, &b, 0, 0) && b == held && updated.length == 1);
    assert(whole_text_owner(b)->references == 41);
    assert(!rt_pop_header_list(s, &updated, &b) && b == second && !updated.length);
    assert(whole_text_owner(b)->references == 47);
    assert(rt_pop_header_list(s, &updated, &b) == PANIC && b == second && !updated.length);
    rt_catch(s, NULL);
    rt_drop_unique_whole_text(&b);
    rt_drop_header_list(&updated);
    assert(s->heap == baseline);
}

static PackedList nested_test_item(State *s, uint64_t word) {
    PackedList item = {0};
    assert(!rt_new_unique_packed(s, &item, LIST | U64));
    assert(!rt_push_unique_packed(s, &item, word, LIST | U64));
    return item;
}

static uint64_t nested_test_word(PackedList item) {
    uint64_t word = 0;
    assert(item.length == 1);
    memcpy(&word, item.allocation->data, sizeof(word));
    return word;
}

static void native_nested_mutation(State *s) {
    size_t baseline = s->heap;
    PackedList list = {0}, item = nested_test_item(s, 1);
    assert(!rt_push_nested_list(s, &list, &item));
    item = nested_test_item(s, 2);
    assert(!rt_push_nested_list(s, &list, &item));
    item = nested_test_item(s, 3);
    Allocation *held = item.allocation;
    assert(rt_set_nested_list(s, &list, &item, 3, 0) == PANIC);
    assert(item.allocation == held && list.length == 2);
    rt_catch(s, NULL);
    assert(!rt_set_nested_list(s, &list, &item, 1, 0) && !item.allocation);
    item = nested_test_item(s, 4);
    assert(!rt_insert_nested_list(s, &list, &item, 0, 0) && !item.allocation);
    assert(list.length == 3);
    assert(!rt_reverse_nested_list(s, &list));
    uint64_t expected[] = {3,1,4};
    for (size_t j = 0; j < list.length; ++j) {
        PackedList cell;
        memcpy(&cell, list.allocation->data + j*sizeof(cell), sizeof(cell));
        assert(nested_test_word(cell) == expected[j]);
    }
    item = nested_test_item(s, 99);
    assert(!rt_remove_nested_list(s, &list, &item, 1, 0));
    assert(list.length == 2 && nested_test_word(item) == 1);
    assert(!rt_pop_nested_list(s, &list, &item) && list.length == 1 && nested_test_word(item) == 4);
    assert(!rt_pop_nested_list(s, &list, &item) && !list.length && nested_test_word(item) == 3);
    held = item.allocation;
    assert(rt_pop_nested_list(s, &list, &item) == PANIC && item.allocation == held);
    rt_catch(s, NULL);
    rt_drop_unique_packed(&item);
    rt_drop_nested_list(&list);
    assert(s->heap == baseline);
}

static void native_nested_snapshots(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    PackedList source = {0}, destination = {0};
    for (unsigned j = 0; j < 3; ++j) {
        PackedList item = nested_test_item(s, 10+j);
        item.allocation->references = 63+j;
        assert(!rt_push_nested_list(s, &source, &item));
    }
    PackedList old = nested_test_item(s, 99);
    assert(!rt_push_nested_list(s, &destination, &old));
    Allocation *before = destination.allocation;
    int64_t bounds[2] = {1,3};
    unsigned flags = LIST_LEVEL | LIST | U64;
    size_t used = s->heap;
    BorrowedSpan span = {0};
    assert(!rt_borrow_nested_list(s, &span, &source, bounds, flags));
    assert(span.data == source.allocation->data + sizeof(PackedList) && span.length == 2 && s->heap == used);
    PackedList borrowed;
    memcpy(&borrowed, span.data, sizeof(borrowed));
    assert(nested_test_word(borrowed) == 11 && borrowed.allocation->references == 64);
    BorrowedSpan tail = {0};
    int64_t tail_bounds[2] = {1,2};
    assert(!rt_borrow_nested_span(s, &tail, &span, tail_bounds, flags));
    assert(tail.length == 1 && tail.data == span.data + sizeof(PackedList) && s->heap == used);
    memcpy(&borrowed, tail.data, sizeof(borrowed));
    assert(nested_test_word(borrowed) == 12 && borrowed.allocation->references == 65);
    int64_t bad_bounds[2] = {-1,3};
    assert(rt_borrow_nested_list(s, &span, &source, bad_bounds, flags) == PANIC);
    assert(span.data == source.allocation->data + sizeof(PackedList) && span.length == 2 && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = used;
    assert(rt_snapshot_nested_list(s, &destination, &source, bounds, flags) == ERROR);
    assert(destination.allocation == before && destination.length == 1 && source.length == 3 && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    int64_t invalid[2] = {-1,3};
    assert(rt_snapshot_nested_list(s, &destination, &source, invalid, flags) == PANIC);
    assert(destination.allocation == before && destination.length == 1 && source.length == 3 && s->heap == used);
    rt_catch(s, NULL);
    assert(!rt_snapshot_nested_list(s, &destination, &source, bounds, flags));
    assert(destination.length == 2 && source.length == 3);
    for (unsigned j = 0; j < 2; ++j) {
        PackedList src, dst;
        memcpy(&src, source.allocation->data + (j+1)*sizeof(src), sizeof(src));
        memcpy(&dst, destination.allocation->data + j*sizeof(dst), sizeof(dst));
        assert(src.allocation != dst.allocation && nested_test_word(src) == 11+j &&
               nested_test_word(dst) == 11+j && src.allocation->references == 64+j);
    }
    PackedList span_copy = {0};
    assert(!rt_clone_nested_span(s, &span_copy, &span, flags));
    assert(span_copy.length == 2);
    PackedList cloned;
    memcpy(&cloned, span_copy.allocation->data, sizeof(cloned));
    memcpy(&borrowed, span.data, sizeof(borrowed));
    assert(cloned.allocation != borrowed.allocation && nested_test_word(cloned) == 11);
    assert(!rt_snapshot_nested_span(s, &span_copy, &span, tail_bounds, flags));
    assert(span_copy.length == 1);
    memcpy(&cloned, span_copy.allocation->data, sizeof(cloned));
    memcpy(&borrowed, tail.data, sizeof(borrowed));
    assert(cloned.allocation != borrowed.allocation && nested_test_word(cloned) == 12);
    rt_drop_nested_list(&span_copy);
    assert(!rt_reverse_nested_list(s, &destination));
    PackedList first;
    memcpy(&first, destination.allocation->data, sizeof(first));
    assert(nested_test_word(first) == 12);
    bounds[0] = bounds[1] = 1;
    assert(!rt_snapshot_nested_list(s, &destination, &source, bounds, flags));
    assert(!destination.allocation && !destination.length && source.length == 3);
    rt_drop_nested_list(&source);
    rt_drop_nested_list(&destination);
    assert(s->heap == baseline);
}

static void native_nested_scalar_paths(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    PackedList outer = {0}, child = {0};
    assert(!rt_push_unique_packed(s, &child, 11, LIST | U64));
    assert(!rt_push_nested_list(s, &outer, &child));
    assert(!rt_push_nested_list(s, &outer, &child));
    unsigned long long type = LIST | U64 | (1ull << 32);
    uint64_t args[] = {0, 99, 0};
    assert(!rt_set_nested_scalar(s, &outer, args, type));
    PackedList after;
    memcpy(&after, outer.allocation->data, sizeof(after));
    assert(nested_test_word(after) == 99);
    args[1] = 77;
    assert(!rt_stream_nested_scalar(s, &outer, args, type | STREAM_STORE));
    assert(nested_test_word(after) == 77);
    args[2] = 1;
    assert(rt_set_nested_scalar(s, &outer, args, type) == PANIC);
    rt_catch(s, NULL);
    assert(nested_test_word(after) == 77);
    args[0] = (uint64_t)-1;
    args[1] = 55;
    size_t used = s->heap;
    *heap_limit(s) = used;
    assert(rt_push_nested_scalar(s, &outer, args, type | (1ull << 40)) == ERROR);
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(!child.allocation && !child.length && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_push_nested_scalar(s, &outer, args, type | (1ull << 40)));
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(child.length == 1 && nested_test_word(child) == 55);
    for (unsigned j = 0; j < 64; ++j) {
        args[1] = j;
        assert(!rt_push_nested_scalar(s, &outer, args, type | (1ull << 40)));
    }
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(child.length == 65);
    uint64_t first, last;
    memcpy(&first, child.allocation->data, sizeof(first));
    memcpy(&last, child.allocation->data + 64 * sizeof(last), sizeof(last));
    assert(first == 55 && last == 63);
    size_t capacity = payload_bytes(child.allocation) / sizeof(uint64_t);
    for (size_t j = child.length; j < capacity; ++j) {
        args[1] = j;
        assert(!rt_push_nested_scalar(s, &outer, args, type | (1ull << 40)));
    }
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(child.length == capacity);
    used = s->heap;
    *heap_limit(s) = used;
    assert(rt_extend_nested_scalar_cell(s, &outer, (uint64_t)-1, outer.allocation->data + sizeof(child), type | (1ull << 40)) == ERROR);
    PackedList unchanged;
    memcpy(&unchanged, outer.allocation->data + sizeof(child), sizeof(child));
    assert(unchanged.allocation == child.allocation && unchanged.length == child.length && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_extend_nested_scalar_cell(s, &outer, (uint64_t)-1, outer.allocation->data + sizeof(child), type | (1ull << 40)));
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(child.length == 2 * capacity);
    assert(!memcmp(child.allocation->data, child.allocation->data + capacity*sizeof(uint64_t),
                   capacity*sizeof(uint64_t)));
    // A different child is an independent live span. Force relocation
    // and refusal, then verify the old source survives both paths.
    capacity = payload_bytes(child.allocation) / sizeof(uint64_t);
    for (size_t j = child.length; j < capacity; ++j) {
        args[1] = j;
        assert(!rt_push_nested_scalar(s, &outer, args, type | (1ull << 40)));
    }
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    assert(child.length == capacity && nested_test_word(after) == 77);
    used = s->heap;
    *heap_limit(s) = used;
    assert(rt_extend_nested_scalar_cell(s, &outer, (uint64_t)-1, outer.allocation->data, type | (1ull << 40)) == ERROR);
    memcpy(&unchanged, outer.allocation->data + sizeof(child), sizeof(child));
    assert(unchanged.allocation == child.allocation && unchanged.length == child.length &&
           s->heap == used && nested_test_word(after) == 77);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_extend_nested_scalar_cell(s, &outer, (uint64_t)-1, outer.allocation->data, type | (1ull << 40)));
    memcpy(&child, outer.allocation->data + sizeof(child), sizeof(child));
    memcpy(&last, child.allocation->data + capacity*sizeof(last), sizeof(last));
    assert(child.length == capacity+1 && last == 77 && nested_test_word(after) == 77);
    PackedList empty = {0};
    assert(!rt_push_nested_list(s, &outer, &empty));
    assert(!rt_extend_nested_scalar_cell(s, &outer, 1, outer.allocation->data + 2*sizeof(child), type));
    assert(rt_extend_nested_scalar_cell(s, &outer, 3, outer.allocation->data, type) == PANIC);
    rt_catch(s, NULL);
    rt_drop_nested_list(&outer);
    assert(s->heap == baseline);
}

static void native_nested_lists(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    PackedList outer = {0}, child = {0}, moved = {0};
    assert(!rt_new_nested_list(s, &outer, 1));
    assert(!rt_new_unique_packed(s, &child, LIST | I32));
    assert(!rt_push_unique_packed(s, &child, 41, LIST | I32));
    assert(!rt_push_unique_packed(s, &child, 42, LIST | I32));
    Allocation *first = child.allocation;
    first->references = 43;
    assert(!rt_push_nested_list(s, &outer, &child) && !child.allocation && !child.length);
    PackedList stored;
    memcpy(&stored, outer.allocation->data, sizeof(stored));
    assert(stored.allocation == first && stored.length == 2);
    assert(first->references == 43);
    size_t capacity = payload_bytes(outer.allocation) / sizeof(PackedList);
    while (outer.length < capacity) assert(!rt_push_nested_list(s, &outer, &child));
    assert(!rt_new_unique_packed(s, &child, LIST | I64));
    assert(!rt_push_unique_packed(s, &child, 17, LIST | I64));
    Allocation *second = child.allocation;
    second->references = 47;
    size_t used = s->heap;
    Allocation *original = outer.allocation;
    *heap_limit(s) = used;
    assert(rt_push_nested_list(s, &outer, &child) == ERROR && s->problem == E_MEMORY);
    assert(outer.allocation == original && outer.length == capacity &&
           child.allocation == second && child.length == 1 && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(!rt_push_nested_list(s, &outer, &child) && !child.allocation && !child.length);
    assert(outer.length == capacity + 1 && second->references == 47);
    rt_move_nested_list(&moved, &outer);
    assert(!outer.allocation && !outer.length && moved.length == capacity + 1);
    memcpy(&stored, moved.allocation->data + capacity*sizeof(PackedList), sizeof(stored));
    assert(stored.allocation == second && stored.length == 1);
    rt_drop_nested_list(&moved);
    assert(!moved.allocation && !moved.length && s->heap == baseline);
}

static void native_header_insert(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    PackedList list = {0};
    unsigned char *source = NULL, *cell;
    assert(!rt_unique_clone_native_text(s, &source, (const unsigned char *)"a", 1));
    unsigned char *first = source;
    assert(!rt_push_header_list(s, &list, &source) && !source);
    size_t capacity = payload_bytes(list.allocation) / sizeof(cell);
    while (list.length < capacity) assert(!rt_push_header_list(s, &list, &source));
    assert(!rt_unique_clone_native_text(s, &source, (const unsigned char *)"b", 1));
    unsigned char *second = source;
    whole_text_owner(second)->references = 47;
    size_t used = s->heap;
    Allocation *original = list.allocation;
    *heap_limit(s) = used;
    assert(rt_insert_header_list(s, &list, &source, 0, 0) == ERROR && s->problem == E_MEMORY);
    assert(source == second && list.length == capacity && list.allocation == original && s->heap == used);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    assert(rt_insert_header_list(s, &list, &source, capacity+1, 0) == PANIC && s->problem == P_INDEX);
    assert(source == second && list.length == capacity && list.allocation == original);
    rt_catch(s, NULL);
    assert(!rt_insert_header_list(s, &list, &source, 0, 0) && !source);
    assert(list.length == capacity+1 && whole_text_owner(second)->references == 47);
    memcpy(&cell, list.allocation->data, sizeof(cell));
    assert(cell == second);
    memcpy(&cell, list.allocation->data + sizeof(cell), sizeof(cell));
    assert(cell == first);
    rt_drop_header_list(&list);
    assert(s->heap == baseline);

    struct { size_t length; unsigned char text[1]; } fixed = {1, {'x'}};
    assert(!rt_insert_static_header_list(s, &list, (unsigned char *)&fixed, 0, 0));
    assert(!rt_insert_static_header_list(s, &list, NULL, UINT64_MAX, RELATIVE));
    memcpy(&cell, list.allocation->data, sizeof(cell));
    assert(!cell && list.length == 2);
    memcpy(&cell, list.allocation->data+sizeof(cell), sizeof(cell));
    assert(cell == (unsigned char *)&fixed);
    rt_drop_unique_packed(&list);
    assert(s->heap == baseline);
}

static void native_header_sort(State *s) {
    enum { CELLS = 64 };
    size_t baseline = s->heap;
    PackedList list = {0};
    unsigned char *owners[CELLS];
    for (unsigned j = 0; j < CELLS; ++j) {
        unsigned char key = (unsigned char)((j * 37) % 19);
        unsigned char *value = NULL;
        assert(!rt_unique_clone_native_text(s, &value, &key, 1));
        owners[j] = value;
        whole_text_owner(value)->references = j + 1;
        assert(!rt_push_header_list(s, &list, &value) && !value);
    }
    size_t used = s->heap;
    Allocation *allocation = list.allocation;
    assert(!rt_sort_header_list(s, &list));
    assert(s->heap == used && list.allocation == allocation && list.length == CELLS);
    bool seen[CELLS] = {0};
    unsigned char previous = 0;
    for (unsigned j = 0; j < CELLS; ++j) {
        unsigned char *cell;
        memcpy(&cell, list.allocation->data + j * sizeof(cell), sizeof(cell));
        unsigned k = 0;
        while (k < CELLS && owners[k] != cell) ++k;
        assert(k < CELLS && !seen[k] && whole_text_owner(cell)->references == k+1);
        seen[k] = true;
        unsigned char current = whole_text_chars(cell)[0];
        assert(current >= previous);
        previous = current;
    }
    rt_drop_header_list(&list);
    assert(s->heap == baseline);
    assert(!rt_sort_header_list(s, &list) && !rt_sort_header_list16(s, &list));
    struct { size_t length; uint16_t units[2]; } texts[] = {{1,{0x100}}, {1,{0xff}}, {0,{0}}, {2,{0xff,0}}};
    for (unsigned j = 0; j < 4; ++j)
        assert(!rt_push_static_header_list(s, &list, (unsigned char *)&texts[j]));
    assert(!rt_sort_header_list16(s, &list));
    unsigned order[] = {2,1,3,0};
    for (unsigned j = 0; j < 4; ++j) {
        unsigned char *cell;
        memcpy(&cell, list.allocation->data + j*sizeof(cell), sizeof(cell));
        assert(cell == (unsigned char *)&texts[order[j]]);
    }
    rt_drop_unique_packed(&list);
    assert(s->heap == baseline);
}

static void unique_scalar_lists(State *s) {
    size_t baseline = s->heap, prior = *heap_limit(s);
    Type type = LIST | I32;
    PackedList list = {0}, clone = {0};
    assert(!rt_new_unique_packed(s, &list, type));
    for (uint64_t i = 1; i <= 4; ++i) assert(!rt_push_unique_packed(s, &list, i, type));
    list.allocation->references = 41;
    assert(!rt_reverse_unique_packed(s, &list, type));
    assert(list.allocation->references == 41);
    assert(!rt_insert_unique_packed(s, &list, 0, 7, type));
    assert(rt_pop_packed(s, &list, type).bits == 1);
    assert(rt_remove_unique_packed(s, &list, 1, type).bits == 4);
    assert(!rt_sort_unique_packed32(s, &list, type));
    assert(list.length == 3 && scalar_cell_bits(list.allocation->data, I32) == 2 &&
           scalar_cell_bits(list.allocation->data + 8, I32) == 7);
    assert(!rt_extend_unique_packed_list(s, &list, &list, type));
    assert(list.length == 6 && scalar_cell_bits(list.allocation->data + 12, I32) == 2);
    assert(!rt_clone_unique_packed(s, &clone, &list, type));
    assert(clone.allocation != list.allocation && clone.length == list.length);
    const uint32_t external[] = {17, 19};
    size_t before = clone.length;
    assert(!rt_extend_unique_packed_span(s, &clone, (const unsigned char *)external, 2, type));
    assert(clone.length == before + 2 && list.length == before);
    assert(scalar_cell_bits(clone.allocation->data + before*4, I32) == 17 &&
           scalar_cell_bits(clone.allocation->data + (before+1)*4, I32) == 19);
    assert(!rt_extend_unique_packed_span(s, &clone, NULL, 0, type));
    PackedList slice = {0};
    const int64_t bounds[] = {1, 4}, invalid[] = {-1, 3};
    Allocation *source = list.allocation;
    uint32_t references = source->references;
    assert(!rt_snapshot_unique_span(s, &slice, source->data, list.length, bounds, type));
    assert(slice.length == 3 && slice.allocation != source && source->references == references);
    for (size_t j = 0; j < slice.length; ++j)
        assert(scalar_cell_bits(slice.allocation->data + j*4, I32) == scalar_cell_bits(source->data+(j+1)*4, I32));
    BorrowedSpan view = {0};
    assert(!rt_view_borrowed_words(s, &view, source->data, list.length, bounds, type));
    assert(view.data == source->data + 4 && view.length == 3 && source->references == references);
    PackedList copied_view = {0};
    assert(!rt_clone_unique_span(s, &copied_view, view.data, view.length, type));
    assert(copied_view.length == view.length && copied_view.allocation != source &&
           source->references == references && !memcmp(packed_data(&copied_view), view.data, view.length * 4));
    Allocation *copied_owner = copied_view.allocation;
    size_t copied_heap = s->heap;
    *heap_limit(s) = copied_heap;
    assert(rt_clone_unique_span(s, &copied_view, view.data, view.length, type) == ERROR);
    assert(s->problem == E_MEMORY && copied_view.allocation == copied_owner &&
           copied_view.length == view.length && s->heap == copied_heap && source->references == references);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    rt_drop_unique_packed(&copied_view);
    uint64_t snapshot = scalar_cell_bits(slice.allocation->data, I32);
    store_scalar_cell(source->data + 4, 99, I32);
    assert(scalar_cell_bits(slice.allocation->data, I32) == snapshot);
    assert(scalar_cell_bits(view.data, I32) == 99);
    Allocation *old = slice.allocation;
    size_t used_slice = s->heap;
    assert(rt_snapshot_unique_span(s, &slice, source->data, list.length, invalid, type) == PANIC);
    assert(s->problem == P_INDEX && slice.allocation == old && slice.length == 3 && s->heap == used_slice);
    rt_catch(s, NULL);
    *heap_limit(s) = used_slice;
    assert(rt_snapshot_unique_span(s, &slice, source->data, list.length, bounds, type) == ERROR);
    assert(s->problem == E_MEMORY && slice.allocation == old && slice.length == 3 && s->heap == used_slice);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    rt_drop_unique_packed(&slice);
    size_t capacity = payload_bytes(list.allocation) / 4;
    while (list.length < capacity) assert(!rt_push_unique_packed(s, &list, 8, type));
    size_t used = s->heap, length = list.length;
    Allocation *owner = list.allocation;
    *heap_limit(s) = used;
    assert(rt_push_unique_packed(s, &list, 8, type) == ERROR && s->problem == E_MEMORY);
    assert(list.allocation == owner && list.length == length && s->heap == used);
    rt_catch(s, NULL);
    assert(rt_extend_unique_packed_span(s, &list, (const unsigned char *)external, 2, type) == ERROR);
    assert(s->problem == E_MEMORY && list.allocation == owner && list.length == length && s->heap == used);
    rt_catch(s, NULL);
    assert(!rt_reverse_unique_packed(s, &list, type));
    assert(rt_pop_packed(s, &list, type).reason == R_OK);
    assert(rt_remove_unique_packed(s, &list, list.length, type).reason == P_INDEX);
    rt_catch(s, NULL);
    *heap_limit(s) = prior;
    rt_drop_unique_packed(&clone);
    rt_drop_unique_packed(&list);
    assert(s->heap == baseline);
}

static void packed_lists(State *s) {
    for (Type t = BOOL; t <= F64; ++t) {
        Type list = t | LIST;
        size_t size = element_bytes(t);
        assert(size == (t <= U8 ? 1 : t <= U16 ? 2 : t <= U32 || t == F32 ? 4 : 8));
        Value xs = {0};
        assert(!allocate_value(s, &xs, 0, list));
        assert(!xs.owner && !xs.length && !s->heap);
        uint64_t expected[8193];
        for (size_t i = 0; i < 8193; ++i) {
            uint64_t bits = random_bits();
            if (t == BOOL) bits &= 1;
            else if (integer(t)) bits = normalize(t, bits);
            else bits = bits_real((double)(float)((int)i - 3000) * 0.25);
            expected[i] = bits;
            Value input = number(bits);
            assert(!rt_append(s, &xs, &input, NULL, list));
            assert(xs.stride == (int64_t)size && xs.length == (int64_t)i + 1);
            assert(payload_bytes(xs.owner) >= (i + 1) * size);
            assert(!(xs.owner->extent & MANAGED_LIST) && s->heap == allocated_bytes(xs.owner));
        }
        assert(!rt_extend(s, &xs, &xs, NULL, list));
        Value alias = retain(xs);
        assert(!rt_reverse(s, &alias, NULL, NULL, list));
        assert(alias.owner != xs.owner);
        for (int64_t i = 0; i < xs.length; ++i) {
            assert(list_value(xs, i, t).bits == expected[i % 8193]);
            assert(list_value(alias, i, t).bits == expected[8192 - i % 8193]);
        }
        release(alias);
        release(xs);
        assert(!s->heap);
    }
}

/* Independent oracle for the language's contiguous two-bound range.
 * Reversal is an explicit operation, not a hidden slice step. */
static int64_t reference_bound(int64_t x,int64_t length,bool relative) {
    if (relative) {
        if (x>=0) return length;
        if (x < -length) return 0;
        return length+x;
    }
    if (x<0) return 0;
    return x>=length?length:x;
}

static int reference_contiguous_view(State *s,Value *dst,Value *base,const int64_t *bounds,unsigned flags) {
    int64_t len=base->length,lo=bounds[0],hi=bounds[1];
    if ((lo<0 && !(flags&RELATIVE)) || (hi<0 && !(flags&REL_END))) return failure(s,P_INDEX);
    lo=flags&OMIT_START?0:reference_bound(lo,len,(flags&RELATIVE)!=0);
    hi=flags&OMIT_END?len:reference_bound(hi,len,(flags&REL_END)!=0);
    Value v=retain(*base);
    v.length=hi>lo?hi-lo:0;
    if (v.length) v.bits=(uintptr_t)(data(v)+lo*element_bytes(element(instruction_type(flags))));
    replace(dst,v);
    return OK;
}

static void compact_slices(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        unsigned width = element_bytes(item);
        PackedList root = {0};
        Value generic = {0};
        assert(!allocate_value(&ref, &generic, 0, type));
        for (unsigned i = 0; i < 11; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .25) : i;
            assert(!rt_push_packed(&s, &root, bits, type));
            assert(!rt_append(&ref, &generic, &(Value){.bits = bits}, NULL, type));
        }
        static const int64_t endpoints[] = {-20, -11, -1, 0, 1, 10, 11, 20};
        for (unsigned mask = 0; mask < 16; ++mask) {
            unsigned flags = type | (mask & 1 ? RELATIVE : 0) | (mask & 2 ? REL_END : 0) |
                             (mask & 4 ? OMIT_START : 0) | (mask & 8 ? OMIT_END : 0);
            for (size_t low = 0; low < sizeof(endpoints) / sizeof(*endpoints); ++low)
                for (size_t high = 0; high < sizeof(endpoints) / sizeof(*endpoints); ++high) {
                    const int64_t bounds[] = {endpoints[low], endpoints[high]};
                    PackedSlice typed = {0};
                    Value old = {0};
                    int expected = rt_view_words(&ref, &old, &generic, bounds, flags);
                    assert(rt_view_packed(&s, &typed, &root, bounds, flags) == expected);
                    if (expected) {
                        assert(s.problem == ref.problem);
                        assert(!typed.allocation && !typed.length && !typed.offset);
                        rt_catch(&ref, NULL);
                        rt_catch(&s, NULL);
                        continue;
                    }
                    assert(typed.allocation == root.allocation && typed.length == (uint32_t)old.length);
                    assert(typed.offset == (uint32_t)(data(old) - data(generic)));
                    assert(reference_count(root.allocation) == reference_count(generic.owner));
                    for (uint32_t j = 0; j < typed.length; ++j)
                        assert(scalar_cell_bits(typed.allocation->data + typed.offset + j * width, item) ==
                               list_value(old, j, item).bits);
                    PackedSlice copy = {0};
                    rt_copy_slice(&copy, &typed);
                    rt_move_slice(&copy, &typed);
                    assert(!typed.allocation && copy.allocation == root.allocation);
                    rt_drop_slice(&copy);
                    release(old);
                }
        }
        PackedSlice selected = {0}, nested = {0};
        const int64_t middle[] = {2, 8}, tail[] = {1, 4};
        assert(!rt_view_packed(&s, &selected, &root, middle, type));
        assert(!rt_view_slice(&s, &nested, &selected, tail, type));
        assert(selected.length == 6 && selected.offset == 2 * width);
        assert(nested.length == 3 && nested.offset == 3 * width);
        Value old_selected = {0}, old_nested = {0};
        assert(!rt_view_words(&ref, &old_selected, &generic, middle, type));
        assert(!rt_view_words(&ref, &old_nested, &old_selected, tail, type));
        Allocation *first = selected.allocation;
        assert(reference_count(first) == 3 && reference_count(generic.owner) == 3);
        const int64_t bad[] = {-1, 2};
        PackedSlice prior = nested;
        assert(rt_view_slice(&s, &nested, &selected, bad, type) == PANIC && s.problem == P_INDEX);
        assert(nested.allocation == prior.allocation && nested.offset == prior.offset && nested.length == prior.length);
        assert(reference_count(first) == 3);
        rt_catch(&s, NULL);
        uint64_t before = scalar_cell_bits(first->data + nested.offset, item);
        assert(s.heap == ref.heap);
        s.limit = s.heap;
        ref.limit = ref.heap;
        assert(rt_set_packed(&s, &root, 0, 3, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_set(&ref, &generic, &(Value){.bits = 0}, &(Value){.bits = 3}, type) == ERROR && ref.problem == E_MEMORY);
        assert(root.allocation == first && reference_count(first) == 3 && s.heap == ref.heap);
        assert(scalar_cell_bits(first->data + nested.offset, item) == before);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        s.limit = ref.limit = MAX_HEAP;
        assert(!rt_set_packed(&s, &root, 0, 3, type));
        assert(!rt_set(&ref, &generic, &(Value){.bits = 0}, &(Value){.bits = 3}, type));
        assert(root.allocation != first && scalar_cell_bits(first->data + nested.offset, item) == before);
        assert(s.heap == ref.heap && before == list_value(old_nested, 0, item).bits);
        rt_drop_slice(&selected);
        rt_drop_packed(&root);
        rt_drop_slice(&nested);
        release(old_selected);
        release(old_nested);
        release(generic);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void borrowed_subviews(void) {
    unsigned char raw[9 * 8] = {0};
    BorrowedSubview *const windows[] = {
        rt_view_borrowed_contiguous8, rt_view_borrowed_contiguous16,
        rt_view_borrowed_contiguous32, rt_view_borrowed_contiguous64
    };
    for (unsigned j = 0; j < 4; ++j) {
        size_t width = (size_t)1 << j;
        BorrowedSpan source = {raw, 9}, span = {0};
        State state = {0};
        const int64_t bounds[] = {2, 6}, empty[] = {2, 2}, invalid[] = {-1, 6};
        assert(!windows[j](&state, &span, &source, bounds, 0));
        assert(span.data == raw + 2 * width && span.length == 4);
        assert(!windows[j](&state, &span, &source, empty, 0));
        assert(span.data == raw && !span.length);
        assert(windows[j](&state, &span, &source, invalid, 0) == PANIC);
        assert(span.data == raw && !span.length);
    }
    int32_t cells[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    BorrowedSpan root = {(const unsigned char *)cells, 9};
    Value generic = {.bits = (uintptr_t)cells, .length = 9, .stride = 4};
    static const int64_t endpoints[] = {INT64_MIN, -11, -5, -1, 0, 1, 5, 9, 11, INT64_MAX};
    for (unsigned flags = 0; flags < 16; ++flags) {
        unsigned options = LIST | I32 | (flags & 1 ? RELATIVE : 0) | (flags & 2 ? REL_END : 0) |
                           (flags & 4 ? OMIT_START : 0) | (flags & 8 ? OMIT_END : 0);
        for (size_t lo = 0; lo < sizeof(endpoints) / sizeof(*endpoints); ++lo)
            for (size_t hi = 0; hi < sizeof(endpoints) / sizeof(*endpoints); ++hi) {
                const int64_t bounds[] = {endpoints[lo], endpoints[hi]};
                State state = {0}, ref = {0};
                BorrowedSpan result = root;
                Value old = {0};
                int status = rt_view_words(&ref, &old, &generic, bounds, options);
                assert(rt_view_borrowed_contiguous32(&state, &result, &result, bounds, options) == status);
                State words = {0};
                BorrowedSpan actual = root;
                assert(rt_view_borrowed_words(&words, &actual, root.data, root.length, bounds, options) == status);
                assert(actual.data == result.data && actual.length == result.length && words.problem == state.problem);
                if (status) {
                    assert(state.problem == ref.problem);
                    assert(result.data == root.data && result.length == root.length);
                } else {
                    assert(result.length == (size_t)old.length);
                    if (result.length) assert(result.data == data(old));
                    for (size_t j = 0; j < result.length; ++j)
                        assert(scalar_cell_bits(result.data + j * 4, I32) == list_value(old, j, I32).bits);
                }
                assert(!state.heap && !ref.heap && cells[0] == 1 && cells[8] == 9);
            }
    }
}

static void contiguous_nested_slices(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        int32_t width = (int32_t)element_bytes(item);
        PackedList root = {0};
        Value generic = {0};
        assert(!allocate_value(&ref, &generic, 0, type));
        for (unsigned i = 0; i < 13; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .25) : i;
            assert(!rt_push_packed(&s, &root, bits, type));
            assert(!rt_append(&ref, &generic, &(Value){.bits = bits}, NULL, type));
        }
        static const int64_t starts[] = {0, 1, 2, 5, 10, 11, 12};
        for (size_t k = 0; k < sizeof(starts) / sizeof(*starts); ++k) {
            unsigned flags = type | OMIT_END;
            const int64_t bounds[] = {starts[k], 0};
            PackedSlice typed = {0}, nested = {0};
            Value old = {0}, old_nested = {0};
            int expected = reference_contiguous_view(&ref, &old, &generic, bounds, flags);
            assert(rt_view_packed(&s, &typed, &root, bounds, flags) == expected);
            if (expected) {
                assert(s.problem == ref.problem && !typed.allocation);
                rt_catch(&ref, NULL);
                rt_catch(&s, NULL);
                continue;
            }
            assert(typed.length == (uint32_t)old.length);
            assert(typed.offset == (uint32_t)(data(old) - data(generic)));
            const int64_t full[] = {0, 0};
            unsigned rev = type | OMIT_START | OMIT_END;
            assert(!reference_contiguous_view(&ref, &old_nested, &old, full, rev));
            assert(!rt_move_view_slice(&s, &nested, &typed, full, rev));
            assert(!typed.allocation && nested.allocation == root.allocation);
            assert(nested.length == (uint32_t)old_nested.length);
            for (uint32_t j = 0; j < nested.length; ++j)
                assert(scalar_cell_bits(nested.allocation->data + nested.offset + (int64_t)j * width, item) ==
                       list_value(old_nested, j, item).bits);
            rt_copy_slice(&typed, &nested);
            rt_move_slice(&typed, &nested);
            PackedSlice clone = {0};
            Value old_clone = {0};
            assert(!rt_clone_slice(&s, &clone, &typed, type));
            assert(!duplicate(&ref, &old_clone, old_nested, (size_t)old_nested.length, type));
            assert(clone.offset == 0 && clone.length == typed.length);
            assert(s.heap == ref.heap);
            Allocation *shared = typed.allocation;
            uint32_t offset = typed.offset;
            s.limit = s.heap;
            ref.limit = ref.heap;
            assert(rt_set_slice(&s, &typed, 0, 0, type) == ERROR && s.problem == E_MEMORY);
            assert(rt_set(&ref, &old_nested, &(Value){.bits = 0}, &(Value){.bits = 0}, type) == ERROR && ref.problem == E_MEMORY);
            assert(typed.allocation == shared && typed.offset == offset && s.heap == ref.heap);
            rt_catch(&s, NULL);
            rt_catch(&ref, NULL);
            s.limit = ref.limit = MAX_HEAP;
            assert(!rt_set_slice(&s, &typed, 0, 0, type));
            assert(!rt_set(&ref, &old_nested, &(Value){.bits = 0}, &(Value){.bits = 0}, type));
            assert(typed.offset == 0 && typed.allocation != shared);
            for (unsigned i = 0; i < 20; ++i) {
                uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .25) : i;
                assert(!rt_push_slice(&s, &typed, bits, type));
                assert(!rt_append(&ref, &old_nested, &(Value){.bits = bits}, NULL, type));
                assert(typed.length == (uint32_t)old_nested.length && s.heap == ref.heap);
            }
            for (uint32_t j = 0; j < typed.length; ++j)
                assert(scalar_cell_bits(typed.allocation->data + j * width, item) == list_value(old_nested, j, item).bits);
            for (uint32_t j = 0; j < clone.length; ++j)
                assert(scalar_cell_bits(clone.allocation->data + j * width, item) == list_value(old_clone, j, item).bits);
            rt_drop_slice(&clone);
            rt_drop_slice(&typed);
            release(old_clone);
            release(old_nested);
            release(old);
        }
        PackedSlice last = {0}, retained = {0};
        const int64_t bounds[] = {1, 0}, nested[] = {1, 0};
        assert(!rt_move_view_packed(&s, &retained, &root, bounds, type | OMIT_END));
        assert(!rt_move_view_slice(&s, &last, &retained, nested, type | OMIT_END));
        assert(!retained.allocation && !root.allocation && last.length == 11);
        assert(reference_count(last.allocation) == 1);
        rt_drop_slice(&last);
        release(generic);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void compact_slice_last_use(void) {
    State s = {.limit = MAX_HEAP};
    PackedList source = {0};
    PackedSlice first = {0}, second = {0};
    for (uint64_t i = 1; i <= 6; ++i) assert(!rt_push_packed(&s, &source, i, LIST | I32));
    Allocation *owner = source.allocation;
    const int64_t bounds[] = {1, 5, 1}, invalid[] = {-1, 3, 1};
    assert(rt_move_view_packed(&s, &first, &source, invalid, LIST | I32) == PANIC && s.problem == P_INDEX);
    assert(source.allocation == owner && source.length == 6 && !first.allocation);
    assert(reference_count(owner) == 1);
    rt_catch(&s, NULL);
    assert(!rt_view_packed(&s, &first, &source, bounds, LIST | I32));
    assert(reference_count(owner) == 2);
    assert(!rt_move_view_packed(&s, &first, &source, bounds, LIST | I32));
    assert(!source.allocation && !source.length && first.allocation == owner && first.length == 4);
    assert(reference_count(owner) == 1 && first.offset == 4);
    assert(rt_move_view_slice(&s, &second, &first, invalid, LIST | I32) == PANIC && s.problem == P_INDEX);
    assert(first.allocation == owner && first.length == 4 && !second.allocation);
    rt_catch(&s, NULL);
    assert(!rt_move_view_slice(&s, &second, &first, bounds, LIST | I32));
    assert(!first.allocation && !first.length && second.allocation == owner && second.length == 3);
    assert(second.offset == 8 && reference_count(owner) == 1);
    assert(scalar_cell_bits(owner->data + second.offset, I32) == 3);
    rt_drop_slice(&second);
    assert(!s.heap);
    shutdown_heap(&s);
}

static void compact_slice_mutations(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        unsigned width = element_bytes(item);
        PackedList root = {0};
        PackedSlice slice = {0}, clone = {0};
        Value generic = {0}, old = {0}, old_clone = {0};
        assert(!allocate_value(&ref, &generic, 0, type));
        for (unsigned i = 0; i < 20; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .5) : i;
            assert(!rt_push_packed(&s, &root, bits, type));
            assert(!rt_append(&ref, &generic, &(Value){.bits = bits}, NULL, type));
        }
        const int64_t bounds[] = {3, 15};
        assert(!rt_view_packed(&s, &slice, &root, bounds, type));
        assert(!reference_contiguous_view(&ref, &old, &generic, bounds, type));
        assert(!rt_clone_slice(&s, &clone, &slice, type));
        assert(!duplicate(&ref, &old_clone, old, (size_t)old.length, type));
        assert(clone.offset == 0 && clone.length == slice.length && clone.allocation != slice.allocation);
        assert(s.heap == ref.heap);
        Allocation *source = slice.allocation;
        s.limit = s.heap;
        ref.limit = ref.heap;
        assert(rt_set_slice(&s, &slice, 0, 0, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_set(&ref, &old, &(Value){.bits = 0}, &(Value){.bits = 0}, type) == ERROR && ref.problem == E_MEMORY);
        assert(slice.allocation == source && slice.offset == 3 * width && slice.length == 12 && s.heap == ref.heap);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        s.limit = ref.limit = MAX_HEAP;
        assert(!rt_set_slice(&s, &slice, 0, 0, type));
        assert(!rt_set(&ref, &old, &(Value){.bits = 0}, &(Value){.bits = 0}, type));
        assert(slice.allocation != source && slice.offset == 0);
        for (unsigned i = 0; i < 20; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .25) : i;
            assert(!rt_push_slice(&s, &slice, bits, type));
            assert(!rt_append(&ref, &old, &(Value){.bits = bits}, NULL, type));
            assert(slice.length == (uint32_t)old.length && s.heap == ref.heap);
        }
        for (uint32_t j = 0; j < slice.length; ++j)
            assert(scalar_cell_bits(slice.allocation->data + j * width, item) == list_value(old, j, item).bits);
        for (uint32_t j = 0; j < clone.length; ++j)
            assert(scalar_cell_bits(clone.allocation->data + j * width, item) == list_value(old_clone, j, item).bits);
        PackedSlice lone = {0};
        Value old_lone = {0};
        const int64_t tail[] = {1, 6};
        assert(!rt_view_slice(&s, &lone, &slice, tail, type));
        assert(!reference_contiguous_view(&ref, &old_lone, &old, tail, type));
        rt_drop_slice(&slice);
        release(old);
        old = (Value){0};
        assert(exclusive_owner(lone.allocation) && exclusive_owner(old_lone.owner) && lone.offset == width);
        s.limit = s.heap;
        ref.limit = ref.heap;
        assert(rt_set_slice(&s, &lone, 0, 0, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_set(&ref, &old_lone, &(Value){.bits = 0}, &(Value){.bits = 0}, type) == ERROR && ref.problem == E_MEMORY);
        assert(lone.offset == width && s.heap == ref.heap);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        s.limit = ref.limit = MAX_HEAP;
        assert(!rt_set_slice(&s, &lone, 0, 0, type));
        assert(!rt_set(&ref, &old_lone, &(Value){.bits = 0}, &(Value){.bits = 0}, type));
        assert(lone.offset == 0 && s.heap == ref.heap);
        rt_drop_slice(&lone);
        release(old_lone);
        rt_drop_slice(&clone);
        rt_drop_packed(&root);
        release(old);
        release(old_clone);
        release(generic);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void scalar_list_compare(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        PackedList first = {0}, second = {0}, empty = {0};
        Value a = {0}, b = {0}, u = {0}, v = {0};
        assert(!allocate_value(&ref, &a, 0, type));
        assert(!allocate_value(&ref, &b, 0, type));
        for (unsigned i = 0; i < 13; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ?
                bits_real(i == 3 ? __builtin_nan("") : i == 4 ? -0.0 : (double)(i % 7)-3.0) :
                normalize(item, (uint64_t)((int)(i % 7)-3));
            assert(!rt_push_packed(&s, &first, bits, type));
            assert(!rt_append(&ref, &a, &(Value){.bits = bits}, NULL, type));
            if (i < 12) {
                assert(!rt_push_packed(&s, &second, bits, type));
                assert(!rt_append(&ref, &b, &(Value){.bits = bits}, NULL, type));
            }
        }
        PackedSlice left = {0};
        PackedSlice right = {0}, blank = {0};
        const int64_t ab[] = {1, 10}, bb[] = {2, 0};
        assert(!rt_view_packed(&s, &left, &first, ab, type));
        assert(!reference_contiguous_view(&ref, &u, &a, ab, type));
        assert(!rt_view_packed(&s, &right, &second, bb, type | OMIT_END));
        assert(!reference_contiguous_view(&ref, &v, &b, bb, type | OMIT_END));
#define CHECK_COMPARISONS(name) do { \
    for (Operator op = EQ; op <= GE; ++op) { \
        assert(rt_compare_pp_##name(&s, &first, &second, op) == relation(op, compare_value(type, a, b))); \
        assert(rt_compare_pv_##name(&s, &first, &right, op) == relation(op, compare_value(type, a, v))); \
        assert(rt_compare_vp_##name(&s, &left, &second, op) == relation(op, compare_value(type, u, b))); \
        assert(rt_compare_vv_##name(&s, &left, &right, op) == relation(op, compare_value(type, u, v))); \
        assert(rt_compare_pv_##name(&s, &empty, &blank, op) == relation(op, 0)); \
        assert(rt_compare_vp_##name(&s, &right, &empty, op) == relation(op, 1)); \
        assert(rt_compare_cc_##name(first.allocation->data, first.length, second.allocation->data, second.length, op) == relation(op, compare_value(type, a, b))); \
        assert(rt_compare_cc_##name(left.allocation->data + left.offset, left.length, \
                                   right.allocation->data + right.offset, right.length, op) == relation(op, compare_value(type, u, v))); \
        assert(rt_compare_cc_##name(NULL, 0, NULL, 0, op) == relation(op, 0)); \
        assert(rt_compare_cc_##name(right.allocation->data + right.offset, right.length, NULL, 0, op) == relation(op, 1)); \
    } \
} while (0)
        switch (item) {
        case BOOL: CHECK_COMPARISONS(bool); break;
        case I8: CHECK_COMPARISONS(i8); break;
        case U8: CHECK_COMPARISONS(u8); break;
        case I16: CHECK_COMPARISONS(i16); break;
        case U16: CHECK_COMPARISONS(u16); break;
        case I32: CHECK_COMPARISONS(i32); break;
        case U32: CHECK_COMPARISONS(u32); break;
        case I64: CHECK_COMPARISONS(i64); break;
        case U64: CHECK_COMPARISONS(u64); break;
        case F32: CHECK_COMPARISONS(f32); break;
        case F64: CHECK_COMPARISONS(f64); break;
        }
#undef CHECK_COMPARISONS
        rt_drop_slice(&left);
        rt_drop_slice(&right);
        rt_drop_packed(&first);
        rt_drop_packed(&second);
        release(u);
        release(v);
        release(a);
        release(b);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void scalar_list_extend_sort(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    Operation *sorts[] = {[1] = rt_sort8, [2] = rt_sort16, [4] = rt_sort32, [8] = rt_sort64};
    int (*const packed_sorts[])(State *, PackedList *, Type) = {
        [1] = rt_sort_packed8, [2] = rt_sort_packed16, [4] = rt_sort_packed32, [8] = rt_sort_packed64
    };
    int (*const slice_sorts[])(State *, PackedSlice *, Type) = {
        [1] = rt_sort_slice8, [2] = rt_sort_slice16, [4] = rt_sort_slice32, [8] = rt_sort_slice64
    };
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        size_t width = element_bytes(item);
        PackedList list = {0};
        Value old = {0}, old_view = {0}, old_slice = {0};
        assert(!allocate_value(&ref, &old, 0, type));
        for (unsigned i = 0; i < 31; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ?
                bits_real(i == 0 ? -0.0 : i == 1 ? 0.0 : i == 2 ? __builtin_nan("") : (double)(i % 7) - 3.0) :
                normalize(item, (uint64_t)((int)(i % 7) - 3));
            assert(!rt_push_packed(&s, &list, bits, type));
            assert(!rt_append(&ref, &old, &(Value){.bits = bits}, NULL, type));
        }
        assert(!rt_extend_packed_list(&s, &list, &list, type));
        assert(!rt_extend(&ref, &old, &old, NULL, type));
        assert(list.length == (size_t)old.length && s.heap == ref.heap);
        assert(!memcmp(packed_data(&list), data(old), list.length * width));
        PackedSlice view = {0};
        PackedSlice slice = {0};
        const int64_t suffix[] = {2, 0}, contiguous[] = {1, 20};
        assert(!rt_view_packed(&s, &view, &list, suffix, type | OMIT_END));
        assert(!reference_contiguous_view(&ref, &old_view, &old, suffix, type | OMIT_END));
        assert(!rt_view_packed(&s, &slice, &list, contiguous, type));
        assert(!reference_contiguous_view(&ref, &old_slice, &old, contiguous, type));
        Allocation *allocation = view.allocation;
        uint32_t length = view.length, offset = view.offset;
        s.limit = s.heap;
        ref.limit = ref.heap;
        assert(rt_extend_slice_view(&s, &view, &view, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_extend(&ref, &old_view, &old_view, NULL, type) == ERROR && ref.problem == E_MEMORY);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        assert(slice_sorts[width](&s, &view, type) == ERROR && s.problem == E_MEMORY);
        assert(sorts[width](&ref, &old_view, NULL, NULL, type) == ERROR && ref.problem == E_MEMORY);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        assert(view.allocation == allocation && view.length == length && view.offset == offset);
        assert(s.heap == ref.heap);
        s.limit = ref.limit = MAX_HEAP;
        assert(!rt_extend_slice_view(&s, &slice, &view, type));
        assert(!rt_extend(&ref, &old_slice, &old_view, NULL, type));
        assert(slice.length == (uint32_t)old_slice.length && slice.offset == 0);
        assert(!memcmp(slice.allocation->data, data(old_slice), slice.length * width));
        assert(!rt_extend_slice_view(&s, &view, &view, type));
        assert(!rt_extend(&ref, &old_view, &old_view, NULL, type));
        assert(view.offset == 0 && view.length == (uint32_t)old_view.length);
        assert(!memcmp(view.allocation->data, data(old_view), view.length * width));
        assert(!rt_extend_slice_list(&s, &view, &list, type));
        assert(!rt_extend(&ref, &old_view, &old, NULL, type));
        assert(!slice_sorts[width](&s, &view, type));
        assert(!sorts[width](&ref, &old_view, NULL, NULL, type));
        assert(!memcmp(view.allocation->data, data(old_view), view.length * width));
        assert(!slice_sorts[width](&s, &slice, type));
        assert(!sorts[width](&ref, &old_slice, NULL, NULL, type));
        assert(!memcmp(slice.allocation->data, data(old_slice), slice.length * width));
        assert(!packed_sorts[width](&s, &list, type));
        assert(!sorts[width](&ref, &old, NULL, NULL, type));
        assert(!memcmp(packed_data(&list), data(old), list.length * width));
        assert(s.heap == ref.heap);
        rt_drop_slice(&view);
        rt_drop_slice(&slice);
        rt_drop_packed(&list);
        release(old);
        release(old_view);
        release(old_slice);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void scalar_list_mutations(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        size_t width = element_bytes(item);
        PackedList root = {0};
        Value generic = {0}, old = {0}, result = {0};
        assert(!allocate_value(&ref, &generic, 0, type));
        for (unsigned i = 0; i < 13; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ? bits_real((double)i + .5) : i;
            assert(!rt_push_packed(&s, &root, bits, type));
            assert(!rt_append(&ref, &generic, &(Value){.bits = bits}, NULL, type));
        }
        // A scalar pop does not overwrite or relocate any backing bytes.
        PackedList argument = {0};
        rt_copy_packed(&argument,&root);
        size_t live=s.heap;
        s.limit=live;
        ScalarNumber tail=rt_pop_packed(&s,&argument,type);
        assert(tail.reason==R_OK && tail.bits==list_value(generic,12,item).bits);
        assert(root.allocation==argument.allocation && root.length==13 && argument.length==12 && s.heap==live);
        assert(reference_count(root.allocation)==2);
        assert(rt_set_packed(&s,&argument,0,0,type)==ERROR && s.problem==E_MEMORY);
        rt_catch(&s,NULL);
        assert(argument.length==12 && root.length==13 && s.heap==live);
        rt_drop_packed(&argument);
        assert(reference_count(root.allocation)==1);
        s.limit=MAX_HEAP;
        PackedSlice view = {0};
        const int64_t bounds[] = {2, 0};
        assert(!rt_view_packed(&s, &view, &root, bounds, type | OMIT_END));
        assert(!reference_contiguous_view(&ref, &old, &generic, bounds, type | OMIT_END));
        Allocation *owner = view.allocation;
        uint32_t length = view.length, offset = view.offset;
        s.limit = s.heap;
        ref.limit = ref.heap;
        Value zero = {0};
        assert(rt_insert_slice(&s, &view, 0, 0, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_insert(&ref, &old, &zero, &zero, type) == ERROR && ref.problem == E_MEMORY);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        assert(rt_remove_slice(&s, &view, 0, type).reason == E_MEMORY);
        assert(rt_remove(&ref, &result, &old, &zero, type) == ERROR);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        PackedSlice shortened={0};
        rt_copy_slice(&shortened,&view);
        Value reference_short=retain(old);
        ScalarNumber tail_view=rt_pop_slice(&s,&shortened,type);
        assert(rt_pop(&ref,&result,&reference_short,NULL,type)==OK);
        assert(tail_view.reason==R_OK && tail_view.bits==result.bits);
        assert(shortened.allocation==owner && shortened.offset==offset && shortened.length==length-1);
        assert(reference_short.length==old.length-1 && reference_short.owner==old.owner);
        rt_drop_slice(&shortened);
        release(reference_short);
        assert(rt_reverse_slice(&s, &view, type) == ERROR && s.problem == E_MEMORY);
        assert(rt_reverse(&ref, &old, NULL, NULL, type) == ERROR);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        assert(view.allocation == owner && view.length == length && view.offset == offset);
        assert(s.heap == ref.heap);
        s.limit = ref.limit = MAX_HEAP;
        assert(!rt_insert_slice(&s, &view, 0, 0, type));
        assert(!rt_insert(&ref, &old, &zero, &zero, type));
        Value last = {.bits = UINT64_MAX};
        uint64_t bits = item == BOOL ? 1 : floating(item) ? bits_real(9.5) : 9;
        assert(!rt_insert_slice(&s, &view, UINT64_MAX, bits, type | RELATIVE));
        assert(!rt_insert(&ref, &old, &last, &(Value){.bits = bits}, type | RELATIVE));
        assert(!rt_reverse_slice(&s, &view, type));
        assert(!rt_reverse(&ref, &old, NULL, NULL, type));
        ScalarNumber removed = rt_remove_slice(&s, &view, UINT64_MAX, type | RELATIVE);
        assert(!rt_remove(&ref, &result, &old, &last, type | RELATIVE));
        assert(removed.reason == R_OK && removed.bits == result.bits);
        ScalarNumber popped = rt_pop_slice(&s, &view, type);
        assert(!rt_pop(&ref, &result, &old, NULL, type));
        assert(popped.reason == R_OK && popped.bits == result.bits);
        assert(view.length == (uint32_t)old.length && view.offset == 0);
        for (uint32_t j = 0; j < view.length; ++j)
            assert(scalar_cell_bits(view.allocation->data + (size_t)j * width, item) == list_value(old, j, item).bits);
        for (size_t j = 0; j < root.length; ++j)
            assert(scalar_cell_bits(packed_data(&root) + j * width, item) == list_value(generic, j, item).bits);
        assert(s.heap == ref.heap);
        assert(rt_remove_slice(&s, &view, UINT64_MAX, type).reason == P_INDEX);
        assert(rt_remove(&ref, &result, &old, &last, type) == PANIC);
        rt_catch(&s, NULL);
        rt_catch(&ref, NULL);
        rt_drop_slice(&view);
        rt_drop_packed(&root);
        release(old);
        release(generic);
        release(result);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void scalar_list_search(void) {
    State s = {.limit = MAX_HEAP}, ref = {.limit = MAX_HEAP};
    int64_t (*const indices[])(State *, const unsigned char *, size_t, uint64_t) = {
        rt_index_packed_bool, rt_index_packed_i8, rt_index_packed_u8, rt_index_packed_i16,
        rt_index_packed_u16, rt_index_packed_i32, rt_index_packed_u32, rt_index_packed_i64,
        rt_index_packed_u64, rt_index_packed_f32, rt_index_packed_f64
    };
    uint64_t (*const counts[])(State *, const unsigned char *, size_t, uint64_t) = {
        rt_count_packed_bool, rt_count_packed_i8, rt_count_packed_u8, rt_count_packed_i16,
        rt_count_packed_u16, rt_count_packed_i32, rt_count_packed_u32, rt_count_packed_i64,
        rt_count_packed_u64, rt_count_packed_f32, rt_count_packed_f64
    };
    ScalarNumber (*const extremes[])(State *, const unsigned char *, size_t, bool) = {
        rt_extreme_packed_i8, rt_extreme_packed_u8, rt_extreme_packed_i16, rt_extreme_packed_u16,
        rt_extreme_packed_i32, rt_extreme_packed_u32, rt_extreme_packed_i64, rt_extreme_packed_u64,
        rt_extreme_packed_f32, rt_extreme_packed_f64
    };
    for (Type item = BOOL; item <= F64; ++item) {
        Type type = LIST | item;
        PackedList list = {0};
        Value generic = {0};
        unsigned lane = item - BOOL;
        assert(!allocate_value(&ref, &generic, 0, type));
        for (unsigned i = 0; i < 25; ++i) {
            uint64_t bits = item == BOOL ? i & 1u : floating(item) ?
                bits_real(i == 0 ? -0.0 : i == 1 ? 0.0 : i == 2 ? __builtin_nan("") : (double)(i % 7) - 3.0) :
                normalize(item, (uint64_t)((int)(i % 7) - 3));
            assert(!rt_push_packed(&s, &list, bits, type));
            assert(!rt_append(&ref, &generic, &(Value){.bits = bits}, NULL, type));
        }
        static const unsigned windows[][2] = {{0, 25}, {0, 1}, {1, 19}, {2, 5}, {12, 25}, {25, 25}};
        for (size_t k = 0; k < sizeof(windows) / sizeof(*windows); ++k) {
            unsigned lo = windows[k][0], hi = windows[k][1];
            size_t length = hi - lo;
            const unsigned char *data_start = packed_data(&list) + lo * element_bytes(item);
            for (unsigned i = 0; i <= list.length; ++i) {
                uint64_t needle = i < list.length ? list_value(generic, i, item).bits :
                    item == BOOL ? 1 : floating(item) ? bits_real(77.0) : normalize(item, 77);
                int64_t first = -1;
                uint64_t count = 0;
                for (unsigned j = lo; j < hi; ++j) {
                    if (compare_numbers(item, list_value(generic, j, item).bits, needle)) continue;
                    if (first < 0) first = j - lo;
                    ++count;
                }
                assert(indices[lane](&s, data_start, length, needle) == first);
                assert(counts[lane](&s, data_start, length, needle) == count);
            }
            if (length && item != BOOL) for (unsigned maximum = 0; maximum < 2; ++maximum) {
                uint64_t expected = list_value(generic, lo, item).bits;
                for (unsigned j = lo + 1; j < hi; ++j) {
                    uint64_t next = list_value(generic, j, item).bits;
                    if (compare_numbers(item, expected, next) == (maximum ? -1 : 1)) expected = next;
                }
                ScalarNumber e = extremes[item - I8](&s, data_start, length, maximum);
                assert(e.reason == R_OK && e.bits == expected);
            }
        }
        assert(indices[lane](&s, NULL, 0, 0) == -1 && counts[lane](&s, NULL, 0, 0) == 0);
        if (floating(item)) {
            const unsigned char *nan_first = packed_data(&list) + 2 * element_bytes(item);
            uint64_t nan = list_value(generic, 2, item).bits;
            assert(extremes[item - I8](&s, nan_first, 3, false).bits == nan);
            assert(extremes[item - I8](&s, nan_first, 3, true).bits == nan);
        }
        if (item != BOOL) {
            assert(extremes[item - I8](&s, NULL, 0, false).reason == R_ABSENT && s.problem == R_ABSENT);
            rt_catch(&s, NULL);
            assert(extremes[item - I8](&s, NULL, 0, true).reason == R_ABSENT && s.problem == R_ABSENT);
            rt_catch(&s, NULL);
        }
        rt_drop_packed(&list);
        release(generic);
        assert(!s.heap && !ref.heap);
    }
    shutdown_heap(&s);
    shutdown_heap(&ref);
}

static void packed_list_layout(State *s) {
    State reference = {.limit = MAX_HEAP};
    for (Type t = BOOL; t <= F64; ++t) {
        Type type = LIST | t;
        size_t width = element_bytes(t);
        PackedList xs = {0}, saved = {0}, moved = {0};
        Value generic = {0};
        assert(!rt_new_packed(s, &xs, type));
        assert(!allocate_value(&reference, &generic, 0, type));
        assert(!xs.allocation && !xs.length && !s->heap);
        for (size_t i = 0; i < 8193; ++i) {
            uint64_t bits = random_bits();
            if (t == BOOL) bits &= 1;
            else if (integer(t)) bits = normalize(t, bits);
            else bits = bits_real((double)(float)((int)i - 3000) * 0.25);
            assert(!rt_push_packed(s, &xs, bits, type));
            assert(!rt_append(&reference, &generic, &(Value){.bits = bits}, NULL, type));
            assert(xs.length == (size_t)generic.length && s->heap == reference.heap);
        }
        assert(!memcmp(packed_data(&xs), data(generic), xs.length * width));
        for (size_t j = 0; j < xs.length; ++j)
            assert(scalar_cell_bits(packed_data(&xs) + j * width, t) == list_value(generic, j, t).bits);
        if (t != BOOL) {
            static PackedSum *const packed_sums[] = {rt_sum_packed_i8, rt_sum_packed_u8, rt_sum_packed_i16,
                rt_sum_packed_u16, rt_sum_packed_i32, rt_sum_packed_u32, rt_sum_packed_i64, rt_sum_packed_u64,
                rt_sum_packed_f32, rt_sum_packed_f64};
            ScalarNumber p = packed_sums[t - I8](s, packed_data(&xs), xs.length);
            uint64_t expected = 0;
            bool overflow = false;
            if (t == F32) {
                float acc = 0;
                for (int64_t j = 0; j < generic.length; ++j)
                    acc += (float)real_bits(list_value(generic, j, t).bits);
                expected = bits_real(acc);
            } else if (t == F64) {
                double acc = 0;
                for (int64_t j = 0; j < generic.length; ++j)
                    acc += real_bits(list_value(generic, j, t).bits);
                expected = bits_real(acc);
            } else if (unsigned_type(t)) {
                for (int64_t j = 0; j < generic.length; ++j) {
                    uint64_t next = list_value(generic, j, t).bits;
                    if (next > maximum(t) - expected) { overflow = true; break; }
                    expected += next;
                }
            } else {
                __int128_t acc = 0;
                for (int64_t j = 0; j < generic.length; ++j) {
                    acc += signed_bits(list_value(generic, j, t).bits);
                    if (acc < -(__int128_t)negative_limit(t) || acc > (__int128_t)maximum(t)) {
                        overflow = true; break;
                    }
                }
                expected = (uint64_t)acc;
            }
            assert((p.reason == R_OK) == !overflow);
            if (overflow) {
                assert(p.reason == P_OVERFLOW && s->problem == P_OVERFLOW);
                rt_catch(s, NULL);
            } else assert(p.bits == expected);
            if (integer(t)) {
                static PackedWrap *const wraps[] = {rt_wrap_packed8, rt_wrap_packed16, rt_wrap_packed32, rt_wrap_packed64};
                unsigned lane = (t - I8) / 2;
                uint64_t modular = 0;
                for (int64_t j = 0; j < generic.length; ++j) modular += list_value(generic, j, t).bits;
                assert(wraps[lane](s, packed_data(&xs), xs.length, type | WRAP) == normalize(t, modular));
            }
        }
        rt_copy_packed(&saved, &xs);
        rt_copy_packed(&saved, &saved);
        Allocation *old = xs.allocation;
        size_t limit = *heap_limit(s);
        *heap_limit(s) = s->heap;
        assert(rt_push_packed(s, &xs, 0, type) == ERROR && s->problem == E_MEMORY);
        assert(xs.allocation == old && saved.allocation == old && xs.length == 8193);
        rt_catch(s, NULL);
        *heap_limit(s) = limit;
        assert(!rt_set_packed(s, &xs, 0, UINT64_MAX, type | RELATIVE));
        assert(xs.allocation != old && saved.allocation == old);
        assert(!memcmp(packed_data(&saved), data(generic), saved.length * width));
        assert(!memcmp(packed_data(&xs), packed_data(&saved), (xs.length - 1) * width));
        assert(!rt_clone_packed(s, &moved, &saved, type));
        assert(moved.allocation != saved.allocation && moved.length == saved.length);
        assert(!memcmp(packed_data(&moved), packed_data(&saved), saved.length * width));
        assert(rt_set_packed(s, &xs, 0, UINT64_MAX, type) == PANIC && s->problem == P_INDEX);
        rt_catch(s, NULL);
        rt_move_packed(&moved, &xs);
        assert(!xs.allocation && !xs.length && moved.length == 8193);
        rt_drop_packed(&moved);
        rt_drop_packed(&saved);
        release(generic);
        assert(!s->heap && !reference.heap);
    }
    shutdown_heap(&reference);
    Frame frame;
    struct { unsigned char *text[1]; PackedList lists[2]; } only = {0};
    assert((size_t)((unsigned char *)&only.lists[0] - (unsigned char *)&only) == packed_slot_offset(0, 1, 0));
    assert(sizeof(only) == packed_slot_offset(0, 1, 2));
    assert(rt_reserve_default(s, sizeof(only) + sizeof(frame), &frame) == OK);
    assert(reserve_whole_text(s, &only.text[0], 17, 17));
    assert(!rt_new_packed(s, &only.lists[0], LIST | I32 | (8 << 8)));
    assert(!rt_push_packed(s, &only.lists[0], 42, LIST | I32));
    rt_copy_packed(&only.lists[1], &only.lists[0]);
    assert(failure(s, E_BAD_VALUE) == ERROR);
    assert(rt_leave_packed_only(s, only.text, 1, 2) == ERROR && !s->heap && !s->stack);
    rt_catch(s, NULL);
    struct { Value generic[1]; unsigned char *text[1]; PackedList list[1]; } mixed = {0};
    assert((size_t)((unsigned char *)&mixed.list[0] - (unsigned char *)&mixed) == packed_slot_offset(1, 1, 0));
    assert(rt_reserve_default(s, sizeof(mixed) + sizeof(frame), &frame) == OK);
    assert(!allocate_value(s, &mixed.generic[0], 8, STR));
    assert(reserve_whole_text(s, &mixed.text[0], 17, 17));
    assert(!rt_new_packed(s, &mixed.list[0], LIST | F64 | (8 << 8)));
    assert(rt_leave_packed(s, mixed.generic, 1, 1, 1) == OK && !s->heap && !s->stack);
    struct { Value generic[1]; unsigned char *text[1]; PackedSlice slice[1]; } borrowed = {0};
    PackedList root = {0};
    assert((size_t)((unsigned char *)&borrowed.slice[0] - (unsigned char *)&borrowed) == packed_slot_offset(1, 1, 0));
    assert(rt_reserve_default(s, sizeof(borrowed) + sizeof(frame), &frame) == OK);
    assert(!allocate_value(s, &borrowed.generic[0], 8, STR));
    assert(reserve_whole_text(s, &borrowed.text[0], 17, 17));
    assert(!rt_push_packed(s, &root, 42, LIST | I32));
    const int64_t bounds[] = {0, 1, 1};
    assert(!rt_move_view_packed(s, &borrowed.slice[0], &root, bounds, LIST | I32));
    assert(!root.allocation);
    assert(failure(s, E_BAD_VALUE) == ERROR);
    assert(rt_leave_packed_plain(s, borrowed.generic, 1, 1, 1) == ERROR && !s->heap && !s->stack);
    rt_catch(s, NULL);
    struct { Value generic[1]; unsigned char *text[1]; PackedSlice slices[3]; } views = {0};
    assert((size_t)((unsigned char *)&views.slices[2] - (unsigned char *)&views) == packed_slot_offset(1, 1, 2));
    assert(sizeof(views) == packed_slot_offset(1, 1, 3));
    assert(rt_reserve_default(s, sizeof(views) + sizeof(frame), &frame) == OK);
    assert(!allocate_value(s, &views.generic[0], 8, STR));
    assert(reserve_whole_text(s, &views.text[0], 17, 17));
    assert(!rt_new_slice(s, &views.slices[0], LIST | I32 | (8 << 8)));
    assert(!rt_new_slice(s, &views.slices[1], LIST | I32));
    assert(!rt_push_slice(s, &views.slices[1], 42, LIST | I32));
    rt_copy_slice(&views.slices[2], &views.slices[1]);
    assert(failure(s, E_BAD_VALUE) == ERROR);
    assert(rt_leave_packed_plain(s, views.generic, 1, 1, 3) == ERROR && !s->heap && !s->stack);
    rt_catch(s, NULL);
}

static void nested_lists(State *s) {
    Type row = LIST | I32, matrix = row + LIST_LEVEL;
    Value cells = {0}, rows = {0};
    assert(!allocate_value(s, &cells, 1024, row));
    assert(!allocate_value(s, &rows, 1, matrix));
    for (unsigned j = 0; j < 1024; ++j) {
        Value value = number(j);
        assert(!rt_append(s, &cells, &value, NULL, row));
    }
    assert(!rt_append(s, &rows, &cells, NULL, matrix));
    Allocation *buffer = cells.owner, *outer = rows.owner;
    assert(buffer->references == 2 && outer->references == 1);
    release(cells);
    assert(buffer->references == 1 && item(rows, 0)->stride == 4 && rows.stride == sizeof(Value));
    s->limit = s->heap;
    for (unsigned j = 0; j < 1024; ++j) {
        Value index = number(j), value = number(2 * j);
        Value *slot = rt_list_path(s, &rows, &(Value){0}, 1, matrix);
        assert(slot && slot->owner == buffer);
        assert(!rt_set(s, slot, &value, &index, row));
        assert(slot->owner == buffer && rows.owner == outer);
        assert(list_value(*slot, j, I32).bits == j * 2);
    }
    Value alias = retain(rows), last = number(UINT64_MAX);
    assert(!rt_list_path(s, &rows, &last, 1, matrix) && s->problem == P_INDEX);
    rt_catch(s, NULL);
    assert(!rt_list_path(s, &rows, &last, 257, matrix) && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(rows.owner == alias.owner && outer->references == 2 && buffer->references == 1);
    s->limit = MAX_HEAP;
    Value *slot = rt_list_path(s, &rows, &last, 257, matrix);
    assert(slot && rows.owner != alias.owner && slot->owner == buffer && buffer->references == 2);
    s->limit = s->heap;
    Value other = number(73);
    assert(rt_set(s, slot, &other, &(Value){0}, row) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(list_value(*slot, 0, I32).bits == 0 && !compare_value(matrix, rows, alias));
    s->limit = MAX_HEAP;
    assert(!rt_set(s, slot, &other, &(Value){0}, row));
    assert(slot->owner != buffer && buffer->references == 1);
    assert(list_value(*item(alias, 0), 0, I32).bits == 0 && list_value(*slot, 0, I32).bits == 73);
    release(alias);
    for (unsigned i = 1; i < 4096; ++i) {
        Value first = *item(rows, 0);
        assert(!rt_append(s, &rows, &first, NULL, matrix));
    }
    assert(item(rows, 0)->owner->references == 4096 && managed_count(rows.owner) == 4096);
    assert(!rt_extend(s, &rows, &rows, NULL, matrix));
    assert(item(rows, 0)->owner->references == 8192 && rows.length == 8192);
    for (unsigned j = 2; j < MAX_LIST_DEPTH; ++j) {
        matrix += LIST_LEVEL;
        Value next = {0};
        assert(!allocate_value(s, &next, 1, matrix));
        assert(!rt_append(s, &next, &rows, NULL, matrix));
        release(rows);
        rows = next;
    }
    Value path[MAX_LIST_DEPTH] = {0};
    assert(list_depth(matrix) == MAX_LIST_DEPTH && list_leaf(matrix) == I32);
    assert(!rt_list_path(s, &rows, path, MAX_LIST_DEPTH, matrix) && s->problem == P_INDEX);
    rt_catch(s, NULL);
    slot = rt_list_path(s, &rows, path, MAX_LIST_DEPTH - 1, matrix);
    assert(slot && slot->length == 1024 && list_value(*slot, 0, I32).bits == 73);
    release(rows);
    assert(!s->heap);
}

static int64_t simple_find(Value text, Value needle, int64_t start) {
    for (int64_t at = start; at <= text.length - needle.length; ++at) {
        int64_t k = 0;
        while (k < needle.length && unit(text, at + k) == unit(needle, k)) ++k;
        if (k == needle.length) return at;
    }
    return -1;
}

static Value test_string(unsigned char *base, int64_t length) {
    return (Value){.bits = (uintptr_t)base, .length = length, .stride = 1};
}

static void whole_search(State *s) {
    struct { size_t length; unsigned char data[512]; } text = {0}, needle = {0};
    unsigned char *a = (unsigned char *)&text, *b = (unsigned char *)&needle;
    s->facilities = cpu_facilities();
    unsigned limit = cpu_level() >= 3 ? 3 : 2;
    ScalarNumber (*const find[])(State *, unsigned char *, unsigned char *) = {
        rt_find_whole, rt_find_whole_auto, rt_find_whole_target
    };
    uint64_t (*const count[])(State *, unsigned char *, unsigned char *) = {
        rt_count_whole, rt_count_whole_auto, rt_count_whole_target
    };
    uint64_t (*const contains[])(State *, unsigned char *, unsigned char *, unsigned) = {
        rt_contains_whole, rt_contains_whole_auto, rt_contains_whole_target
    };
    for (unsigned trial = 0; trial < 4096; ++trial) {
        text.length = random_bits() % 512;
        needle.length = random_bits() % 128;
        unsigned alphabet = 1u << (random_bits() % 9);
        for (size_t i = 0; i < text.length; ++i) text.data[i] = random_bits() % alphabet;
        for (size_t i = 0; i < needle.length; ++i) needle.data[i] = random_bits() % alphabet;
        if (needle.length && text.length >= needle.length && (trial & 1))
            memcpy(needle.data, text.data + random_bits() % (text.length - needle.length + 1), needle.length);
        Value haystack = test_string(text.data, (int64_t)text.length);
        Value query = test_string(needle.data, (int64_t)needle.length);
        int64_t expected = simple_find(haystack, query, 0);
        uint64_t hits = 0;
        if (!needle.length) hits = text.length + 1;
        else for (int64_t at = expected; at >= 0; at = simple_find(haystack, query, at + query.length)) ++hits;
        for (unsigned variant = 0; variant < limit; ++variant) {
            ScalarNumber result = find[variant](s, a, b);
            if (expected < 0) {
                assert(result.reason == R_ABSENT && s->problem == R_ABSENT);
                rt_catch(s, NULL);
            } else assert(result.reason == R_OK && result.bits == (uint64_t)expected);
            assert(count[variant](s, a, b) == hits);
            assert(contains[variant](s, b, a, 0) == (expected >= 0));
            assert(contains[variant](s, b, a, 1) == (expected < 0));
        }
    }
    assert(rt_find_whole(s, NULL, NULL).bits == 0);
    assert(rt_count_whole(s, NULL, NULL) == 1);
    assert(rt_contains_whole(s, NULL, NULL, 0));
    assert(!s->heap);
    s->facilities = 0;
}

static int64_t simple_span_find(TextSpan text, TextSpan needle, int64_t start, unsigned width) {
    for (int64_t at=start;at<=text.length-needle.length;++at)
        if (!memcmp(text.base + at*width,needle.base,(size_t)needle.length*width)) return at;
    return -1;
}

static void search_views(State *s) {
    unsigned facilities=cpu_facilities();
    unsigned char data_bytes[1088], pattern_bytes[320];
    for (unsigned trial=0;trial<65536;++trial) {
        int64_t n=(int64_t)(random_bits()%513), m=(int64_t)(random_bits()%129);
        bool wide=(trial&8)!=0;
        unsigned width=wide ? 2 : 1;
        unsigned alphabet=1u<<(random_bits()%(wide ? 16u : 9u));
        // Every view is contiguous; vary alignment and both encodings
        // rather than testing a removed strided language operation.
        unsigned char *hay=data_bytes+(random_bits()&31), *query=pattern_bytes+(random_bits()&31);
        TextSpan text={hay,n}, needle={query,m};
        for (int64_t i=0;i<n;++i) {
            unsigned unit=(unsigned)(random_bits()%alphabet);
            if (wide) store_unit16(hay+2*i,(uint16_t)unit);
            else hay[i]=(unsigned char)unit;
        }
        for (int64_t j=0;j<m;++j) {
            unsigned unit=(unsigned)(random_bits()%alphabet);
            if (wide) store_unit16(query+2*j,(uint16_t)unit);
            else query[j]=(unsigned char)unit;
        }
        if (m && n>=m && (trial&1)) {
            int64_t pos=(int64_t)(random_bits()%(uint64_t)(n-m+1));
            memcpy(query,hay+pos*width,(size_t)m*width);
            if (trial&2) query[(size_t)(random_bits()%(uint64_t)m)*width]^=1;
        }
        s->facilities=trial&4 ? facilities : 0;
        Pattern pattern=prepare_pattern(needle,wide ? NULL : select_find(s),wide);
        int64_t start=(int64_t)(random_bits()%(uint64_t)(n+1));
        assert(find_span(&pattern,text,start,wide)==simple_span_find(text,needle,start,width));
        assert(find_span(&pattern,text,0,wide)==simple_span_find(text,needle,0,width));
    }
    s->facilities=0;
    // Legacy ingress cannot smuggle a strided text into the contiguous
    // kernels. The destination is unchanged on rejection.
    unsigned char raw[]="abc";
    Value invalid={.bits=(uintptr_t)(raw+2),.length=3,.stride=-1}, out=number(19);
    assert(rt_case(s,&out,&invalid,NULL,(STR<<8)|UPPER)==ERROR && s->problem==E_DENIED && out.bits==19);
    rt_catch_discard(s);
    TextViewList views={0};
    assert(rt_split_view_list(s,&views,&invalid,(const unsigned char *)"b",1,-1)==ERROR);
    assert(s->problem==E_DENIED && !views.allocation && !views.length);
    rt_catch_discard(s);
    assert(!s->heap);
}

static void vector_tails(State *s) {
    unsigned cpu = cpu_level();
    s->facilities = cpu_facilities();
    PackedWrap *wide[] = {rt_wrap_packed8, rt_wrap_packed16, rt_wrap_packed32, rt_wrap_packed64};
    PackedWrap *narrow[] = {rt_narrow_packed8, rt_narrow_packed16, rt_narrow_packed32, rt_narrow_packed64};
    unsigned char bytes[8192];
    for (size_t i = 0; i < sizeof(bytes); ++i) bytes[i] = (unsigned char)random_bits();
    for (size_t len = 0; len <= 512; ++len) {
        unsigned char *p = bytes + sizeof(bytes) - len;
        unsigned char key = (unsigned char)random_bits();
        unsigned char *first = memchr(p, key, len);
        size_t index = first ? (size_t)(first - p) : len;
        assert(find_byte(1, p, len, key) == index);
        assert(find_byte(cpu, p, len, key) == index);
        size_t matches = 0;
        for (size_t i = 0; i < len; ++i) matches += p[i] == key;
        assert(count_byte_baseline(p, len, key) == matches);
        assert(select_count(s)(p, len, key) == matches);
        int order = memcmp(bytes, p, len);
        assert(compare_bytes(bytes, p, len) == (order > 0) - (order < 0));
        assert(select_compare(s)(bytes, p, len) == (order > 0) - (order < 0));
        assert(!select_compare(s)(p, p, len));
        size_t ascii = 0;
        while (ascii < len && p[ascii] < 128) ++ascii;
        assert(select_ascii(s)(p, len) == ascii);
        assert(ascii_span(p, len) == ascii);
        for (Type t = I8; t <= U64; ++t) {
            size_t step = element_bytes(t);
            Value v = {.bits = (uintptr_t)(bytes + sizeof(bytes) - len * step),
                       .length = (int64_t)len, .stride = (int64_t)step};
            uint64_t expected = 0;
            for (size_t j = 0; j < len; ++j) expected += list_value(v, (int64_t)j, t).bits;
            s->cpu = 1;
            unsigned index_type = (t - I8) / 2;
            assert(narrow[index_type](s, data(v), len, t | WRAP | LIST) == normalize(t, expected));
            s->cpu = cpu;
            assert(wide[index_type](s, data(v), len, t | WRAP | LIST) == normalize(t, expected));
        }
    }
}

static int obligation(State *s, void *unused, void *payload) {
    Value *argument = payload;
    (void)unused;
    unsigned reason = (unsigned)argument->bits;
    argument->bits = 0;
    s->line = (unsigned)argument->length;
    return reason ? failure(s, (Reason)reason) : OK;
}

typedef struct {
    uint64_t link;
    unsigned order;
    Reason reason;
    unsigned *seen;
} GroupProbe;

static int group_probe_join(State *s, void *out, uint64_t *handle) {
    assert(!out && *handle);
    GroupProbe *probe = (GroupProbe *)(uintptr_t)*handle;
    assert(++*probe->seen == probe->order);
    *handle = 0;
    return probe->reason ? failure(s, probe->reason) : OK;
}

static void native_group_layout(void) {
    Frame frame = {0};
    State s = {.frame = &frame};
    struct { uint64_t before; GroupHome group; uint64_t after; } guarded = {
        .before = UINT64_C(0xfedcba9876543210), .after = UINT64_C(0x123456789abcdef0)
    };
    Duty node = {0};
    unsigned seen = 0;
    GroupProbe probes[] = {{0, 1, E_MEMORY, &seen}, {0, 2, P_ZERO, &seen}, {0, 3, R_OK, &seen}};
    rt_group_enter(&s, &guarded.group, &node, group_probe_join);
    for (unsigned j = 0; j < 3; ++j) {
        uint64_t handle = (uintptr_t)&probes[j];
        rt_group_add(&s, &guarded.group, &handle);
        assert(!handle);
    }
    assert(guarded.group.first == (uintptr_t)&probes[0] && guarded.group.last == (uintptr_t)&probes[2]);
    assert(probes[0].link == (uintptr_t)&probes[1] && probes[1].link == (uintptr_t)&probes[2] && !probes[2].link);
    assert(rt_group_exit(&s, &guarded.group, &node) == PANIC);
    assert(seen == 3 && s.problem == P_ZERO && s.secondary.problem == E_MEMORY);
    assert(!frame.duties && !node.payload && !guarded.group.first && !guarded.group.last && !guarded.group.join);
    assert(guarded.before == UINT64_C(0xfedcba9876543210) && guarded.after == UINT64_C(0x123456789abcdef0));
    rt_catch(&s, NULL);
    seen = 0;
    GroupProbe orphan = {0, 1, P_INDEX, &seen};
    uint64_t handle = (uintptr_t)&orphan;
    rt_group_enter(&s, &guarded.group, &node, group_probe_join);
    rt_group_add(&s, &guarded.group, &handle);
    assert(failure(&s, E_MEMORY) == ERROR);
    rt_unwind(&s, 0);
    assert(!frame.duties && seen == 1 && s.tag == PANIC && s.problem == P_INDEX && s.secondary.problem == E_MEMORY);
    rt_catch(&s, NULL);
    assert(guarded.before == UINT64_C(0xfedcba9876543210) && guarded.after == UINT64_C(0x123456789abcdef0));
}

static void scoped_unwind(void) {
    Frame frame = {0};
    State s = {.frame = &frame, .line = 22};
    Value root = number(P_INDEX);
    Value first = {.bits = P_CAST, .length = 33};
    Value last = {.bits = P_OVERFLOW, .length = 44};
    Duty outer, inner, latest;
    rt_track(&s, &outer, &root, obligation);
    Duty *start = frame.duties;
    rt_track(&s, &inner, &first, obligation);
    rt_track(&s, &latest, &last, obligation);
    assert(failure(&s, E_MEMORY) == ERROR);
    rt_unwind(&s, start);
    assert(frame.duties == start && !first.bits && !last.bits && root.bits == P_INDEX);
    assert(s.tag == PANIC && s.problem == P_OVERFLOW && s.line == 44);
    assert(s.secondary.tag == ERROR && s.secondary.problem == E_MEMORY && s.secondary.line == 22);
    assert(s.secondary.more && !s.stack);
    rt_catch(&s, NULL);
    assert(!s.tag && !s.secondary.tag);
    rt_unwind(&s, start);
    assert(!s.tag && root.bits == P_INDEX && frame.duties == start);
    rt_consume(&s, &outer);
    assert(!frame.duties);
}

static int owned_cleanup_failure(State *s, void *unused, void *payload) {
    Value *argument = payload;
    (void)unused;
    s->line = (unsigned)argument->bits;
    argument->bits = 0;
    static const char message[] = "secondary owned";
    size_t length = sizeof(message)-1;
    unsigned char *header = NULL;
    assert(reserve_whole_text(s, &header, length, length));
    memcpy(header, &length, TEXT_PREFIX);
    memcpy(whole_text_chars(header), message, sizeof(message));
    int status = rt_fail_owned_header(s, header, E_CUSTOM);
    rt_drop_whole_text(&header);
    return status;
}

static void owned_diagnostic_unwind(void) {
    Frame frame = {0};
    State s = {.limit = MAX_HEAP, .frame = &frame, .line = 22};
    Value builtin = {.bits = P_INDEX, .length = 33}, owned = number(44);
    Duty first = {0}, last = {0};
    Duty *start = NULL;
    rt_track(&s, &first, &builtin, obligation);
    rt_track(&s, &last, &owned, owned_cleanup_failure);
    static const char message[] = "primary owned";
    size_t length = sizeof(message)-1;
    unsigned char *header = NULL;
    assert(reserve_whole_text(&s, &header, length, length));
    memcpy(header, &length, TEXT_PREFIX);
    memcpy(whole_text_chars(header), message, sizeof(message));
    Allocation *primary_owner = whole_text_owner(header);
    assert(rt_fail_owned_header(&s, header, P_CUSTOM) == PANIC);
    rt_drop_whole_text(&header);
    rt_unwind(&s, start);
    assert(!frame.duties && !owned.bits && !builtin.bits && !s.stack);
    assert(s.tag == PANIC && s.problem == P_CUSTOM && s.line == 22);
    assert(s.secondary.tag == ERROR && s.secondary.problem == E_CUSTOM && s.secondary.line == 44 && s.secondary.more);
    Value primary = reason_payload_value(&s.reason), secondary = reason_payload_value(&s.secondary.reason);
    assert(primary.owner == primary_owner && reference_count(primary.owner) == 1);
    assert(secondary.owner && secondary.owner != primary.owner && reference_count(secondary.owner) == 1);
    assert(primary.length == 13 && !memcmp(data(primary), "primary owned", 13));
    assert(secondary.length == 15 && !memcmp(data(secondary), "secondary owned", 15));
    Value caught = {0};
    rt_catch(&s, &caught);
    assert(caught.owner == primary_owner && reference_count(caught.owner) == 1);
    assert(!s.tag && !s.secondary.tag && !s.secondary.more && s.heap);
    release(caught);
    assert(!s.heap);
    shutdown_heap(&s);
    assert(!s.mapped);
}

static void linked_nodes(void) {
    State s = {.limit = MAX_HEAP};
    for (int region = 0; region < 3; ++region) {
        for (int fail = 0; fail < 2; ++fail) {
            Frame frame;
            NodeAnchor anchor, child;
            uintptr_t nodes[1024];
            Duty guard;
            assert(!rt_reserve_default(&s, 128, &frame));
            if (region) {
                unsigned kind = region == 1 ? SCOPE_ARENA : SCOPE_POOL;
                assert(!rt_enter_region(&s, &guard, 256 * 1024, kind));
            }
            Duty *start = frame.duties;
            rt_nodes_open(&s, &anchor);
            for (unsigned j = 0; j < 1024; ++j) {
                ScalarNumber created = rt_node_new(&s, &anchor, 24);
                assert(!created.reason && created.bits);
                nodes[j] = created.bits;
                allocation_of_payload((unsigned char *)(uintptr_t)nodes[j] - sizeof(NodeBlock))->references = UINT32_C(0x8000002a);
                assert(!(nodes[j] & 7));
                uint64_t *payload = (uint64_t *)nodes[j];
                assert(!payload[0] && !payload[1] && !payload[2]);
                payload[0] = j;
            }
            rt_nodes_open(&s, &child);
            for (unsigned j = 0; j < 768; ++j) {
                unsigned index = j * 67 % 1024;
                assert(*(uint64_t *)nodes[index] == index);
                rt_node_free(&s, nodes[index]);
                ScalarNumber replacement = rt_node_new(&s, &child, 16);
                assert(!replacement.reason && replacement.bits && !*(uint64_t *)(uintptr_t)replacement.bits);
            }
            if (fail) {
                size_t prior = *heap_limit(&s);
                *heap_limit(&s) = 0;
                ScalarNumber missing = rt_node_new(&s, &child, 64);
                assert(missing.reason == E_MEMORY && !missing.bits);
                *heap_limit(&s) = prior;
                assert(s.problem == E_MEMORY);
                assert(rt_leave(&s, NULL, 0) == ERROR && s.problem == E_MEMORY);
                rt_catch(&s, NULL);
            } else {
                rt_nodes_close(&s, &anchor);
                assert(frame.duties == &child.duty);
                rt_nodes_close(&s, &child);
                assert(frame.duties == start);
                if (region) rt_exit_scope(&s, &guard);
                assert(!frame.duties && !rt_leave(&s, NULL, 0));
            }
            assert(!s.frame && !s.stack && !s.region && !s.heap && !s.tag);
        }
    }
    shutdown_heap(&s);
    assert(!s.mapped);
}

static void linked_contents(void) {
    State s = {.limit = MAX_HEAP};
    NodeLayout *layout = malloc(node_layout_bytes(2));
    assert(layout);
    layout->count = 2;
    layout->fields[0] = 8;
    layout->fields[1] = 56;
    for (int fail = 0; fail < 2; ++fail) {
        Frame frame;
        NodeAnchor anchor;
        Value text = {0}, saved = {0};
        assert(!rt_reserve_default(&s, 128, &frame));
        rt_nodes_open_owned(&s, &anchor);
        assert(!allocate_value(&s, &text, 64, STR));
        text.length = 64;
        memset(data(text), 97, 64);
        ScalarNumber first = rt_node_new_owned(&s, &anchor, layout, 96);
        ScalarNumber second = rt_node_new_owned(&s, &anchor, layout, 96);
        assert(!first.reason && !second.reason && first.bits && second.bits);
        rt_node_write(&s, first.bits, &text, 8);
        rt_node_write(&s, second.bits, &text, 56);
        rt_node_write(&s, first.bits, &text, 8);
        release(text);
        rt_node_read(&s, &saved, first.bits, 8);
        assert(saved.length == 64 && data(saved)[0] == 97 && data(saved)[63] == 97);
        rt_node_free_owned(&s, first.bits);
        for (unsigned i = 0; i < 512; ++i) {
            ScalarNumber plain = rt_node_new(&s, &anchor, 32);
            ScalarNumber stored = rt_node_new_owned(&s, &anchor, layout, 96);
            assert(!plain.reason && !stored.reason && plain.bits && stored.bits);
            rt_node_write(&s, stored.bits, &saved, 8);
            if (i & 1) rt_node_write(&s, stored.bits, &saved, 56);
            if (i % 3 == 0) rt_node_free_owned(&s, stored.bits);
            if (i % 5 == 0) rt_node_free(&s, plain.bits);
        }
        if (fail) {
            assert(failure(&s, P_INDEX) == PANIC);
            assert(rt_leave(&s, NULL, 0) == PANIC && s.problem == P_INDEX);
            rt_catch(&s, NULL);
        } else {
            rt_arena_reset(&s, &anchor);
            assert(!anchor.owned && !anchor.plain);
            rt_nodes_close(&s, &anchor);
            assert(!rt_leave(&s, NULL, 0));
        }
        assert(exclusive_owner(saved.owner) && data(saved)[19] == 97);
        release(saved);
        assert(!s.heap && !s.stack);
    }
    free(layout);
    shutdown_heap(&s);
    assert(!s.mapped);
}

static void split_sums(void) {
#define SUM_PAIR(name) {rt_split_##name, rt_split4_##name}
    SplitSum *sums[][2] = {
        SUM_PAIR(i8), SUM_PAIR(u8), SUM_PAIR(i16), SUM_PAIR(u16),
        SUM_PAIR(i32), SUM_PAIR(u32), SUM_PAIR(i64), SUM_PAIR(u64),
        SUM_PAIR(f32), SUM_PAIR(f64)
    };
    SplitSum *modular[][2] = {SUM_PAIR(wrap8), SUM_PAIR(wrap16), SUM_PAIR(wrap32), SUM_PAIR(wrap64)};
#undef SUM_PAIR
    State s = {0};
    unsigned char input[8 * 64 + 1];
    for (int64_t n = 0; n <= 64; ++n) {
        for (size_t j = 0; j < sizeof(input); ++j) input[j] = (unsigned char)random_bits();
        for (Type t = I8; t <= F64; ++t) {
            int64_t step = element_bytes(t);
            unsigned char *start = input + sizeof(input) - n * step;
            for (unsigned count = 1; count <= MAX_SPLIT; ++count) {
                Value v = {.bits = (uintptr_t)start, .length = n, .stride = step};
                unsigned info = t | LIST | (count << 16);
                uint64_t partial[MAX_SPLIT] = {0}, prefix = 0, expected = 0;
                bool overflow = false;
                for (int64_t i = 0; i < n; ++i) {
                    uint64_t x = list_value(v, i, t).bits;
                    if (integer(t)) {
                        overflow |= calculate(t, ADD, prefix, x, &prefix) == OVERFLOW;
                        expected += x;
                    } else {
                        uint64_t *p = partial + i % count;
                        assert(calculate(t, ADD, *p, x, p) == VALID);
                    }
                }
                if (floating(t)) {
                    for (unsigned j = 0; j < count; ++j)
                        assert(calculate(t, ADD, expected, partial[j], &expected) == VALID);
                } else expected = normalize(t, expected);
                ScalarNumber result = sums[t - I8][count == 4](&s, start, (size_t)n, info);
                if (overflow) assert(result.reason == P_OVERFLOW && s.problem == P_OVERFLOW && !result.bits);
                else if (floating(t) && isnan(real_bits(expected)))
                    assert(!result.reason && isnan(real_bits(result.bits)));
                else assert(!result.reason && result.bits == expected);
                if (integer(t)) {
                    result = modular[(t - I8) / 2][count == 4](&s, start, (size_t)n, info | WRAP);
                    assert(!result.reason && result.bits == expected);
                }
            }
        }
    }
    assert(rt_split_i32(&s, NULL, 0, I32 | LIST).reason == P_ASSERT && s.problem == P_ASSERT);
    assert(rt_split_i32(&s, NULL, 0, I32 | LIST | ((MAX_SPLIT + 1) << 16)).reason == P_ASSERT);
}

static int order_unsigned(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int order_signed(const void *a, const void *b) {
    int64_t x = signed_bits(*(const uint64_t *)a), y = signed_bits(*(const uint64_t *)b);
    return (x > y) - (x < y);
}

static int order_real(const void *a, const void *b) {
    double x = real_bits(*(const uint64_t *)a), y = real_bits(*(const uint64_t *)b);
    if (x == y) return !!signbit(y) - !!signbit(x);
    return (x > y) - (x < y);
}

static void sort_case(State *s, Type t, size_t n, bool tight, unsigned pattern) {
    uint64_t expected[8193];
    Value xs = {0};
    Type list = LIST | t;
    assert(!allocate_value(s, &xs, n, list));
    for (size_t i = 0; i < n; ++i) {
        uint64_t raw = random_bits();
        switch (pattern) {
        case 1: raw &= 7; break;
        case 2: raw = n - i; break;
        case 3: raw = i < n / 2 ? i : n - i; break;
        case 4: raw = 0; break;
        case 5: raw &= 255; break;
        }
        uint64_t bits;
        if (integer(t)) bits = normalize(t, raw);
        else if (t == BOOL) bits = raw & 1;
        else {
            double x = (double)signed_bits(raw);
            if (i % 31 == 0) x = i % 2 ? -0.0 : 0.0;
            if (i % 37 == 0) x = i % 2 ? -INFINITY : INFINITY;
            bits = bits_real(t == F32 ? (double)(float)x : x);
        }
        expected[i] = bits;
        Value element_value = number(bits);
        assert(!rt_append(s, &xs, &element_value, NULL, list));
    }
    qsort(expected, n, sizeof(*expected), floating(t) ? order_real :
          unsigned_type(t) ? order_unsigned : order_signed);
    size_t initial = s->heap;
    s->limit = tight ? initial : MAX_HEAP;
    for (int pass = 0; pass < 2; ++pass) {
        Operation *sort[] = {[1] = rt_sort8, [2] = rt_sort16, [4] = rt_sort32, [8] = rt_sort64};
        assert(!sort[element_bytes(t)](s, &xs, NULL, NULL, list));
        assert(s->heap == initial && s->tag == OK);
        for (size_t i = 0; i < n; ++i) assert(list_value(xs, (int64_t)i, t).bits == expected[i]);
    }
    release(xs);
    s->limit = MAX_HEAP;
    assert(!s->heap);
}

/* These are the same raw scalar span entries called directly by native
 * fixed-array code; verify every width without constructing a Value or
 * allocation owner around the caller's storage. */
static void raw_span_sorting(State *s) {
    enum { LIMIT=4097, GUARD=8 };
    _Alignas(uint64_t) unsigned char storage[GUARD+LIMIT*8+GUARD];
    uint64_t expected[LIMIT];
    void (*const kernels[])(State *,unsigned char *,size_t,Type) = {
        [1]=rt_sort_scalar_span8,[2]=rt_sort_scalar_span16,
        [4]=rt_sort_scalar_span32,[8]=rt_sort_scalar_span64
    };
    const size_t lengths[]={0,1,2,25,257,LIMIT};
    size_t initial=s->heap,limit=s->limit;
    for (Type t=BOOL;t<=F64;++t) {
        size_t width=element_bytes(t);
        for (size_t k=0;k<sizeof(lengths)/sizeof(*lengths);++k) {
            size_t n=lengths[k];
            for (unsigned tight=0;tight<2;++tight) {
                memset(storage,0xa7,sizeof(storage));
                unsigned char *data=storage+GUARD;
                for (size_t j=0;j<n;++j) {
                    uint64_t raw=random_bits(),bits;
                    if (t==BOOL) bits=raw&1;
                    else if (integer(t)) bits=normalize(t,raw);
                    else {
                        double x=(double)signed_bits(raw);
                        if (j%31==0) x=j%2?-0.0:0.0;
                        if (j%37==0) x=j%2?-INFINITY:INFINITY;
                        bits=bits_real(t==F32?(double)(float)x:x);
                    }
                    expected[j]=bits;
                    store_scalar_cell(data+j*width,bits,t);
                }
                qsort(expected,n,sizeof(*expected),floating(t)?order_real:unsigned_type(t)?order_unsigned:order_signed);
                s->limit=tight?initial:MAX_HEAP;
                kernels[width](s,data,n,t);
                assert(s->heap==initial && s->tag==OK);
                for (size_t j=0;j<n;++j) assert(scalar_cell_bits(data+j*width,t)==expected[j]);
                for (size_t j=0;j<GUARD;++j) assert(storage[j]==0xa7 && data[n*width+j]==0xa7);
            }
        }
    }
    s->limit=limit;
}

static void sorting(State *s) {
    size_t lengths[] = {0, 1, 2, 23, 24, 25, 65, 1023, 1024, 1025, 8193};
    for (Type type = BOOL; type <= F64; ++type) {
        for (size_t i = 0; i < sizeof(lengths) / sizeof(*lengths); ++i) {
            sort_case(s, type, lengths[i], false, 0);
            sort_case(s, type, lengths[i], true, 0);
        }
        for (unsigned pattern = 1; pattern <= 5; ++pattern) {
            sort_case(s, type, 4096, false, pattern);
            sort_case(s, type, 4096, true, pattern);
        }
    }
    Value text = {0}, xs = {0};
    assert(!duplicate(s, &text, literal("abc"), 3, UNKNOWN));
    for (int i = 0; i < 5000; ++i) {
        Value x = i % 2 ? text : literal("ab");
        assert(!rt_append(s, &xs, &x, NULL, LIST | STR));
    }
    Value copy = retain(xs);
    assert(!rt_sort_text(s, &copy, NULL, NULL, LIST | STR));
    assert(text.owner->references == 5001);
    for (int i = 0; i < 5000; ++i) {
        assert(item(copy, i)->length == (i < 2500 ? 2 : 3));
        assert(item(xs, i)->length == (i % 2 ? 3 : 2));
    }
    release(xs);
    release(copy);
    assert(text.owner->references == 1);
    release(text);
    assert(!s->heap);
}

static void ownership(State *s) {
    Value list = {0}, slice = {0}, string_value = {0}, found = {0};
    assert(!allocate_value(s, &list, 0, LIST | STR));
    assert(!duplicate(s, &string_value, literal("persistent"), 10, false));
    for (int i = 0; i < 1024; ++i) assert(!rt_append(s, &list, &string_value, NULL, LIST | STR));
    assert(string_value.owner->references == 1025);
    assert(!rt_extend(s, &list, &list, NULL, LIST | STR));
    assert((uintptr_t)data(list) % ALLOCATION_ALIGNMENT == 0);
    Value bounds[] = {number(0), number(1024)};
    unsigned flags = LIST | STR;
    assert(!rt_view(s, &slice, &list, bounds, flags));
    assert(slice.length == 1024 && slice.stride == (int64_t)sizeof(Value));
    Value typed = {0};
    assert(!rt_view_words(s, &typed, &list, (const int64_t[]){0, 1024}, flags));
    assert(typed.bits == slice.bits && typed.owner == slice.owner && typed.length == slice.length &&
           typed.stride == slice.stride);
    assert(rt_view_words(s, &typed, &list, (const int64_t[]){-1, 0}, flags) == PANIC && s->problem == P_INDEX);
    assert(typed.bits == slice.bits && typed.owner == slice.owner && typed.length == slice.length);
    rt_catch(s, NULL);
    release(typed);
    assert(!rt_get(s, &found, &slice, &(Value){0}, LIST | STR));
    assert(!compare_value(STR, found, string_value));
    Value replacement = literal("new");
    s->limit = s->heap;
    assert(rt_set(s, &slice, &replacement, &(Value){0}, LIST | STR) == ERROR);
    assert(!compare_value(STR, *item(slice, 0), found));
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;
    assert(!rt_set(s, &slice, &replacement, &(Value){0}, LIST | STR));
    assert(!compare_value(STR, *item(list, 2047), found));
    assert(!compare_value(STR, *item(slice, 0), replacement));
    release(list);
    release(string_value);
    assert(!rt_pop(s, &found, &slice, NULL, LIST | STR));
    release(slice);
    assert(!compare_value(STR, found, literal("persistent")));
    assert(found.owner->references == 1);
    release(found);
    assert(!s->heap);
}

static void text_growth(State *s) {
    Value text = literal("x"), suffix = literal("yz");
    for (unsigned i = 0; i < 18; ++i) {
        assert(rt_text_extend(s, &text, &text, &text) == OK);
        assert(text.owner && text.owner->references == 1);
        assert(text.length == (2 << i) && text.stride == 1);
        assert(managed_count(text.owner) == (size_t)text.length);
        assert(!data(text)[text.length]);
        for (int64_t j = 0; j < text.length; ++j) assert(unit(text, j) == 'x');
    }
    assert(direct_block(text.owner));
    size_t live = s->heap;
    s->limit = live;
    Value backup = text;
    assert(rt_text_extend(s, &text, &text, &text) == ERROR);
    assert(!memcmp(&backup, &text, sizeof(text)) && s->heap == live);
    rt_catch(s, NULL);
    Value count = number(5), one = number(1), repeated = {0};
    assert(rt_text_repeat(s, &repeated, &text, &one, I32) == ERROR);
    assert(!repeated.owner && text.owner == backup.owner && text.owner->references == 1 && s->heap == live);
    rt_catch(s, NULL);
    assert(rt_text_repeat(s, &text, &text, &count, I32) == ERROR);
    assert(!memcmp(&backup, &text, sizeof(text)) && s->heap == live);
    rt_catch(s, NULL);
    assert(rt_text_extend(s, &text, &text, &suffix) == OK);
    assert(unit(text, text.length - 1) == 'z' && !data(text)[text.length]);
    assert(text.owner == backup.owner && s->heap == live);
    s->limit = MAX_HEAP;
    assert(rt_text_repeat(s, &repeated, &text, &one, I32) == OK);
    assert(repeated.owner != text.owner && repeated.length == text.length);
    assert(!memcmp(data(repeated), data(text), (size_t)text.length));
    assert(text.owner->references == 1);
    release(repeated);
    assert(s->heap == live);
    Value shared = retain(text);
    assert(rt_text_extend(s, &text, &text, &shared) == OK);
    assert(text.owner != shared.owner && text.length == shared.length * 2);
    assert(!memcmp(data(text), data(shared), (size_t)shared.length));
    assert(!memcmp(data(text) + shared.length, data(shared), (size_t)shared.length));
    assert(!data(shared)[shared.length] && !data(text)[text.length]);
    release(text);
    shared.bits += shared.length - 3;
    shared.length = 3;
    assert(rt_text_repeat(s, &shared, &shared, &count, I32) == OK);
    assert(shared.length == 15 && !memcmp(data(shared), "xyzxyzxyzxyzxyz", 16));
    assert(managed_count(shared.owner) == 15);
    release(shared);
    assert(!s->heap);
}

static void dynamic_views(State *s) {
    Value list = {0}, item = {0}, views[128];
    assert(rt_view_list(s, &list, NULL, NULL, 0) == OK);
    assert(!list.length && !list.owner && list.stride == 16);
    assert(rt_view_at(s, &item, &list, &(Value){0}, 0) == PANIC && s->problem == P_INDEX);
    rt_catch(s, NULL);
    for (unsigned j = 0; j < 128; ++j)
        views[j] = (Value){.bits = random_bits(), .length = signed_bits(random_bits())};
    assert(rt_view_list(s, &list, views, NULL, 128) == OK);
    assert(list.length == 128 && list.stride == 16 && list.owner->references == 1);
    assert(payload_bytes(list.owner) >= 128 * 16 && payload_bytes(list.owner) < 128 * sizeof(Value));
    for (int j = 0; j < 128; ++j) {
        Value index = number((uint64_t)(j - 128));
        assert(rt_view_at(s, &item, &list, &index, RELATIVE) == OK);
        assert(item.bits == views[j].bits && item.length == views[j].length && !item.owner);
    }
    Value previous = item;
    Value bad[] = {number(128), number(UINT64_MAX), number(INT64_MAX), number(UINT64_C(1) << 63)};
    for (unsigned j = 0; j < sizeof(bad) / sizeof(*bad); ++j) {
        assert(rt_view_at(s, &item, &list, bad + j, 0) == PANIC && s->problem == P_INDEX);
        assert(!memcmp(&item, &previous, sizeof(item)));
        rt_catch(s, NULL);
    }
    s->limit = s->heap;
    Allocation *owner = list.owner;
    assert(rt_view_list(s, &list, views, NULL, 128) == ERROR && s->problem == E_MEMORY);
    assert(list.owner == owner && list.length == 128 && owner->references == 1);
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;
    assert(rt_view_list(s, &list, NULL, NULL, UINT32_MAX) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    release(list);
    assert(!s->heap);
}

static void unicode_scalars(void) {
    for (uint32_t u = 0; u <= 0x10ffff; ++u) {
        if (u >= 0xd800 && u <= 0xdfff) continue;
        unsigned char narrow[6] = {0}, wide[6] = {0}, copy[6] = {0};
        size_t n = encode_utf8(narrow + 1, u);
        size_t m = encode_utf16(wide + 1, u);
        assert(n == 1u + (u >= 128) + (u >= 2048) + (u >= 65536));
        assert(m == 1u + (u >= 65536));
        assert(to_utf16(NULL,narrow+1,n) == m);
        assert(to_utf16(copy+1,narrow+1,n) == m && !memcmp(copy, wide, sizeof(wide)));
        assert(from_utf16(NULL, wide + 1, m, true) == (u < 128 ? 1 : SIZE_MAX));
        assert(from_utf16(copy + 1, wide + 1, m, false) == n && !memcmp(copy + 1, narrow + 1, n));
        uint32_t point;
        assert(decode_utf8(narrow + 1, n, &point) == n && point == u);
        assert(decode_utf16(wide + 1, m, &point) == m && point == u);
        assert(!decode_utf8(narrow + 1, n - 1, &point));
        assert(!decode_utf16(wide + 1, m - 1, &point));
        assert(!copy[0] && !copy[5]);
    }
    for (unsigned u = 0xd800; u <= 0xdfff; ++u) {
        uint16_t pair[] = {(uint16_t)u, 0};
        assert(from_utf16(NULL, (const unsigned char *)pair, 2, false) == SIZE_MAX);
    }
}

static void text_edits(State *s) {
    Value raw = literal("a\xf0\x9f\x98\x80");
    Value text = {0}, decoded = {0}, index = number(1), next = number('b');
    assert(!rt_transcode(s, &text, &raw, NULL, UTF16));
    assert(text.stride == 2 && text.length == 3 && managed_count(text.owner) == 3);
    assert(read_unit16(data(text) + 2) == 0xd83d && read_unit16(data(text) + 4) == 0xde00);
    assert(!read_unit16(data(text) + 6));
    Value shared = retain(text);
    size_t live = s->heap;
    s->limit = live;
    assert(rt_set16(s, &text, &next, &index, UTF16) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    index = number(0);
    assert(rt_set16(s, &text, &next, &index, UTF16) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(rt_transcode(s, &decoded, &shared, NULL, STR) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(s->heap == live && !memcmp(&text, &shared, sizeof(text)));
    assert(read_unit16(data(text)) == 'a' && text.owner->references == 2 && !decoded.owner);
    s->limit = MAX_HEAP;
    assert(!rt_set16(s, &text, &next, &index, UTF16));
    assert(text.owner != shared.owner && read_unit16(data(text)) == 'b' && read_unit16(data(shared)) == 'a');
    assert(!rt_transcode(s, &decoded, &shared, NULL, UTF8));
    assert(decoded.length == 5 && !memcmp(data(decoded), data(raw), 6));
    release(text);
    release(shared);
    release(decoded);
    assert(!s->heap);
    Value a = literal("abc");
    s->limit = 0;
    next = number(255);
    assert(rt_text_set(s, &a, &next, &index, ASCII) == ERROR && s->problem == E_ENCODING);
    rt_catch(s, NULL);
    assert(rt_text_set(s, &a, &next, &index, STR) == ERROR && s->problem == E_MEMORY);
    rt_catch(s, NULL);
    assert(!s->heap && !a.owner && !memcmp(data(a), "abc", 4));
    s->limit = MAX_HEAP;
}

static void unique_plain_rows(State *s, unsigned block) {
    RowLayout *layout = calloc(1, row_layout_size(3, 3));
    assert(layout);
    unsigned span = block ? block : 1;
    // Include non-power-of-two pitches, mixed leaf widths and alignment.
    *layout = (RowLayout){block, block ? (block == 1 ? 24 : 16 * block) : 14, 3, 3, 8, 0, 0};
    layout->columns[0] = (RowColumn){0, 4, 0, 1, 4};
    layout->columns[1] = (RowColumn){block == 1 ? 8 : 4 * span, 8, 1, 1, 8};
    layout->columns[2] = (RowColumn){block == 1 ? 16 : 12 * span, 2, 2, 1, 2};
    RowLeaf *leaves = (RowLeaf *)(void *)(layout->columns + 3);
    leaves[0] = (RowLeaf){I32, 0, 0, 0};
    leaves[1] = (RowLeaf){F64, 1, 0, 0};
    leaves[2] = (RowLeaf){U16, 2, 0, 0};
    PackedList list = {0};
    assert(!rt_new_unique_rows(s, &list, layout, 1));
    // Cross heap classes and direct growth, including SoA relocation.
    for (unsigned j = 0; j < 6000; ++j) {
        uint64_t row[] = {j, bits_real((double)j + .5), j + 3};
        assert(!rt_push_unique_rows(s, &list, layout, row));
        assert(list.length == j + 1);
    }
    size_t capacity = plain_row_capacity(layout, payload_bytes(list.allocation));
    assert(capacity >= list.length && list.length == 6000);
    assert(!(list.allocation->extent & MANAGED_LIST));
    list.allocation->references = UINT32_C(0x12345678);
    for (unsigned j = 0; j < 6000; ++j) {
        const unsigned char *data = packed_data(&list);
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 0), I32) == j);
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 1), F64) == bits_real((double)j + .5));
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 2), U16) == j + 3);
    }
    assert(!rt_reverse_unique_rows(s, &list, layout));
    assert(list.allocation->references == UINT32_C(0x12345678));
    for (unsigned j = 0; j < 6000; ++j) {
        const unsigned char *data = packed_data(&list);
        unsigned k = 5999 - j;
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 0), I32) == k);
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 1), F64) == bits_real((double)k + .5));
        assert(scalar_cell_bits(data + plain_row_column(layout, capacity, j, 2), U16) == k + 3);
    }
    PackedList snapshot = {0};
    int64_t window[] = {28,31};
    assert(!rt_snapshot_unique_rows(s, &snapshot, &list, window, 0, layout));
    assert(snapshot.length == 3 && snapshot.allocation != list.allocation);
    uint64_t snapshot_item[3] = {0};
    assert(!rt_read_unique_row(s, snapshot_item, &snapshot, 0, layout, 0) && snapshot_item[0] == 5971);
    assert(!rt_read_unique_row(s, snapshot_item, &snapshot, 2, layout, 0) && snapshot_item[0] == 5969);
    rt_drop_unique_packed(&snapshot);
    RowWindow anchored = {0};
    assert(!rt_view_anchored_rows(s, &anchored, &list, window, 0, layout));
    assert(anchored.first == 28 && anchored.length == 3);
    assert(!rt_read_anchored_row(s, snapshot_item, &list, &anchored, 2, layout, 0) && snapshot_item[0] == 5969);
    assert(rt_read_anchored_row(s, snapshot_item, &list, &anchored, 3, layout, 0) == PANIC && s->problem == P_INDEX);
    rt_catch(s, NULL);
    RowWindow sub = {0};
    int64_t inner[] = {1,3};
    assert(!rt_subview_anchored_rows(s, &sub, &anchored, inner, 0, layout));
    assert(sub.first == 29 && sub.length == 2);
    int64_t combined[] = {(int64_t)sub.first,(int64_t)sub.length,0,2};
    assert(!rt_snapshot_anchored_rows(s, &snapshot, &list, combined, 0, layout));
    assert(!rt_read_unique_row(s, snapshot_item, &snapshot, 0, layout, 0) && snapshot_item[0] == 5970);
    rt_drop_unique_packed(&snapshot);
    if (block == 1) {
        BorrowedSpan view = {0};
        assert(!rt_view_unique_aos_rows(s, &view, &list, window, 0, layout));
        assert(view.length == 3 && view.data == packed_data(&list) + 28 * layout->pitch);
        assert(!rt_read_aos_row_span(s, snapshot_item, &view, 2, layout, 0) && snapshot_item[0] == 5969);
        BorrowedSpan child = {0};
        assert(!rt_subview_aos_rows(s, &child, &view, inner, 0, layout));
        assert(child.length == 2 && child.data == view.data + layout->pitch);
        assert(!rt_snapshot_aos_row_span(s, &snapshot, &child, (int64_t[]){0,2}, 0, layout));
        assert(!rt_read_unique_row(s, snapshot_item, &snapshot, 0, layout, 0) && snapshot_item[0] == 5970);
        rt_drop_unique_packed(&snapshot);
    }
    PackedList order = {0};
    assert(!rt_new_unique_order(s, &order, &list, 1));
    assert(order.length == list.length);
    uint32_t *indices = (uint32_t *)(void *)order.allocation->data;
    for (uint32_t j = 0; j < order.length; ++j) assert(indices[j] == j);
    // A reverse permutation and a nontrivial cycle both exercise the
    // stable column permutation, preserving all fields.
    for (uint32_t j = 0; j < order.length; ++j) indices[j] = (uint32_t)order.length - 1 - j;
    assert(!rt_sort_unique_rows(s, &list, &order, layout));
    assert(!rt_reverse_unique_rows(s, &list, layout));
    for (uint32_t j = 0; j < order.length; ++j) indices[j] = j;
    indices[0] = 1; indices[1] = 2; indices[2] = 0;
    assert(!rt_sort_unique_rows(s, &list, &order, layout));
    assert(scalar_cell_bits(packed_data(&list) + plain_row_column(layout, capacity, 0, 0), I32) == 5998);
    assert(scalar_cell_bits(packed_data(&list) + plain_row_column(layout, capacity, 2, 0), I32) == 5999);
    for (uint32_t j = 0; j < order.length; ++j) indices[j] = j;
    indices[0] = 2; indices[1] = 0; indices[2] = 1;
    assert(!rt_sort_unique_rows(s, &list, &order, layout));
    for (uint32_t j = 0; j < order.length; ++j) indices[j] = j;
    indices[1] = 0;
    assert(rt_sort_unique_rows(s, &list, &order, layout) == PANIC && s->problem == P_INDEX);
    assert(scalar_cell_bits(packed_data(&list) + plain_row_column(layout, capacity, 0, 0), I32) == 5999);
    rt_catch(s, NULL);
    rt_drop_unique_packed(&order);
    uint64_t end[] = {77, bits_real(9.5), 12};
    uint64_t out[3] = {0};
    assert(!rt_read_unique_row(s, out, &list, 0, layout, 0));
    assert(out[0] == 5999 && out[1] == bits_real(5999.5) && out[2] == 6002);
    assert(!rt_write_unique_row(s, &list, end, 0, layout, 0));
    assert(!rt_read_unique_row(s, out, &list, 0, layout, 0) && !memcmp(out, end, sizeof(out)));
    assert(!rt_insert_unique_row(s, &list, end, 4, layout, 0));
    assert(!rt_remove_unique_row(s, out, &list, 4, layout, 0) && !memcmp(out, end, sizeof(out)));
    assert(!rt_write_unique_row(s, &list, (uint64_t[]){5999,bits_real(5999.5),6002}, 0, layout, 0));
    assert(rt_read_unique_row(s, out, &list, list.length, layout, 0) == PANIC && s->problem == P_INDEX);
    assert(!memcmp(out, end, sizeof(out)));
    rt_catch(s, NULL);
    PackedList other = {0};
    assert(!rt_clone_unique_rows(s, &other, &list, layout));
    assert(other.allocation != list.allocation && other.length == list.length);
    assert(!rt_extend_unique_rows(s, &other, &other, layout, layout));
    assert(other.length == 12000);
    assert(!rt_read_unique_row(s, out, &other, 6000, layout, 0) && out[0] == 5999);
    assert(!rt_read_unique_row(s, out, &other, 11999, layout, 0) && out[0] == 0);
    rt_drop_unique_packed(&other);
    capacity = plain_row_capacity(layout, payload_bytes(list.allocation));
    while (list.length < capacity) assert(!rt_push_unique_rows(s, &list, layout, end));
    Allocation *before = list.allocation;
    size_t used = s->heap;
    s->limit = used;
    assert(rt_push_unique_rows(s, &list, layout, end) == ERROR && s->problem == E_MEMORY);
    assert(list.allocation == before && list.length == capacity && s->heap == used);
    assert(scalar_cell_bits(packed_data(&list) + plain_row_column(layout, capacity, 0, 0), I32) == 5999);
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;

    // The typed nominal failure transfers the same physical allocation
    // regardless of the row's column policy. No repacking is necessary.
    _Alignas(NativeDiagnosticPlan) unsigned char metadata[sizeof(NativeDiagnosticPlan) +
        sizeof(NativeDiagnosticAlternative) + sizeof(NativeDiagnosticField)] = {0};
    NativeDiagnosticPlan *plan = (NativeDiagnosticPlan *)(void *)metadata;
    *plan = (NativeDiagnosticPlan){.payload_bytes=sizeof(PackedList), .count=1};
    unsigned fields = sizeof(*plan) + sizeof(NativeDiagnosticAlternative);
    plan->alternatives[0] = (NativeDiagnosticAlternative){.payload_type=256, .tag=OUTCOME_ERROR_TAG,
        .fields=1, .fields_offset=fields, .plan_offset=sizeof(*plan), .payload_bytes=sizeof(list)};
    *(NativeDiagnosticField *)(void *)(metadata+fields) =
        (NativeDiagnosticField){.type=UNKNOWN, .drop_kind=NATIVE_DIAGNOSTIC_DROP_LIST};
    _Alignas(NativeDiagnosticPacket) unsigned char packet[sizeof(NativeDiagnosticPacket)+sizeof(list)] = {0};
    PackedList caught = {0};
    assert(!rt_new_unique_rows(s, &caught, layout, 1));
    assert(rt_native_outcome_publish(s, plan, OUTCOME_ERROR_TAG, (const unsigned char *)&list, packet)==ERROR);
    list=(PackedList){0};
    rt_native_outcome_take_list(s,&caught,0);
    assert(caught.allocation==before && caught.length==capacity && s->heap==used);
    assert(!rt_read_unique_row(s,out,&caught,0,layout,0) && out[0]==5999);
    rt_catch_discard(s);
    rt_drop_unique_packed(&caught);
    assert(!caught.allocation && !caught.length && !s->heap);
    free(layout);
}

static void unique_static_header_rows(State *s, unsigned block) {
    _Alignas(RowLayout) unsigned char metadata[sizeof(RowLayout)+3*sizeof(RowColumn)+3*sizeof(RowLeaf)]={0};
    RowLayout *layout=(RowLayout *)(void *)metadata;
    unsigned span=block ? block : 1;
    *layout=(RowLayout){.block=block,.pitch=72*span,.count=3,.slots=3,.quantum=8,.managed=2};
    layout->columns[0]=(RowColumn){0,4,0,1,4};
    layout->columns[1]=(RowColumn){8*span,32,1,1,8};
    layout->columns[2]=(RowColumn){40*span,32,2,1,8};
    RowLeaf *leaves=(RowLeaf *)(void *)(layout->columns+3);
    leaves[0]=(RowLeaf){I32,0,0,0};
    leaves[1]=(RowLeaf){STR,1,0,0};
    leaves[2]=(RowLeaf){UTF16,2,0,0};
    assert(native_header_row_repack(layout));
    _Alignas(uint64_t) static const unsigned char raw[TEXT_PREFIX+2]={1,0,0,0,0,0,0,0,'x',0};
    _Alignas(uint64_t) static const unsigned char wide[TEXT_PREFIX+4]={1,0,0,0,0,0,0,0,0x2b,0x4e,0,0};
    PackedList rows={0}, clone={0};
    assert(!rt_new_unique_rows(s,&rows,layout,1));
    for (unsigned j=0;j<70;++j) {
        uint64_t words[]={j,(uintptr_t)raw,(uintptr_t)wide};
        assert(!rt_push_unique_rows(s,&rows,layout,words));
    }
    assert(!rt_clone_unique_rows(s,&clone,&rows,layout));
    uint64_t out[3];
    for (unsigned j=0;j<70;++j) {
        assert(!rt_read_unique_row(s,out,&clone,j,layout,0));
        assert(out[0]==j && out[1]==(uintptr_t)raw && out[2]==(uintptr_t)wide);
    }
    rt_drop_unique_packed(&rows);
    assert(!rt_read_unique_row(s,out,&clone,69,layout,0) && out[1]==(uintptr_t)raw);
    rt_drop_unique_packed(&clone);
    assert(!s->heap);
}

static void recursive_native_rows(State *s,unsigned block,unsigned depth) {
    size_t baseline=s->heap;
    _Alignas(RowLayout) unsigned char metadata[sizeof(RowLayout)+3*sizeof(RowColumn)+3*sizeof(RowLeaf)]={0};
    RowLayout *layout=(RowLayout *)(void *)metadata;
    unsigned span=block?block:1;
    *layout=(RowLayout){.block=block,.pitch=40*span,.count=3,.slots=3,.quantum=8};
    layout->columns[0]=(RowColumn){0,16,0,1,8};
    layout->columns[1]=(RowColumn){16*span,16,1,1,8};
    layout->columns[2]=(RowColumn){32*span,8,2,1,8};
    RowLeaf *leaves=(RowLeaf *)(void *)(layout->columns+3);
    leaves[0]=(RowLeaf){U64,0,0,NATIVE_ROW_HEADER_OWNER|NATIVE_ROW_CHILD_SELF};
    leaves[1]=(RowLeaf){U64,1,0,NATIVE_ROW_HEADER_OWNER|NATIVE_ROW_CHILD_SELF};
    leaves[2]=(RowLeaf){U64,2,0,NATIVE_ROW_HEADER_OWNER};
    PackedList tree={0};
    for (unsigned j=0;j<depth;++j) {
        PackedList side={0},parent={0};
        unsigned char *raw=NULL,*other=NULL;
        assert(!rt_unique_clone_native_text(s,&raw,(const unsigned char *)"root",4));
        assert(!rt_new_recursive_rows(s,&side,layout,1));
        if (j%2) {
            assert(!rt_unique_clone_native_text(s,&other,(const unsigned char *)"side",4));
            assert(!rt_push_recursive_rows(s,&side,layout,(uint64_t[]){0,0,0,0,(uintptr_t)other}));
        }
        // Alternate descent through each of two fields. Some sibling
        // children have reserved but empty allocations; some own a row.
        uint64_t row[5]={(uintptr_t)tree.allocation,tree.length,(uintptr_t)side.allocation,side.length,(uintptr_t)raw};
        if (j%2) { row[0]=(uintptr_t)side.allocation;row[1]=side.length;row[2]=(uintptr_t)tree.allocation;row[3]=tree.length; }
        assert(!rt_push_recursive_rows(s,&parent,layout,row));
        uint64_t roundtrip[5]={0};
        assert(!rt_read_recursive_row(s,roundtrip,&parent,0,layout,0));
        assert(!memcmp(row,roundtrip,sizeof(row)));
        tree=parent;
    }
    rt_drop_recursive_rows(&tree,layout);
    assert(!tree.allocation && !tree.length && s->heap==baseline);
}

static void unique_owned_header_rows(State *s,unsigned block) {
    _Alignas(RowLayout) unsigned char metadata[sizeof(RowLayout)+3*sizeof(RowColumn)+3*sizeof(RowLeaf)]={0};
    RowLayout *layout=(RowLayout *)(void *)metadata;
    unsigned span=block ? block : 1;
    *layout=(RowLayout){.block=block,.pitch=72*span,.count=3,.slots=3,.quantum=8,.managed=2};
    layout->columns[0]=(RowColumn){0,4,0,1,4};
    layout->columns[1]=(RowColumn){8*span,32,1,1,8};
    layout->columns[2]=(RowColumn){40*span,32,2,1,8};
    RowLeaf *leaves=(RowLeaf *)(void *)(layout->columns+3);
    leaves[0]=(RowLeaf){I32,0,0,0};
    leaves[1]=(RowLeaf){STR,1,0,0};
    leaves[2]=(RowLeaf){UTF16,2,0,0};
    assert(native_header_row_repack(layout));
    leaves[1].shape=NATIVE_ROW_HEADER_OWNER|2u;
    leaves[2].shape=NATIVE_ROW_HEADER_OWNER|NATIVE_ROW_HEADER_WIDE;
    _Alignas(uint64_t) static const unsigned char literal[TEXT_PREFIX+2]={1,0,0,0,0,0,0,0,'z',0};
    unsigned char raw[]={'x'}, wide[]={0x2b,0x4e};
    PackedList rows={0},clone={0};
    assert(!rt_new_native_header_rows(s,&rows,layout,1));
    for (unsigned j=0;j<3;++j) {
        unsigned char *a=NULL,*b=NULL;
        if (j!=1) assert(!rt_unique_clone_native_text(s,&a,raw,1));
        else a=(unsigned char *)(uintptr_t)literal;
        assert(!rt_unique_clone_native_text16(s,&b,wide,1));
        assert(!rt_push_unique_rows(s,&rows,layout,(uint64_t[]){j,(uintptr_t)a,(uintptr_t)b}));
    }
    assert(!rt_clone_native_header_rows(s,&clone,&rows,layout));
    for (unsigned j=0;j<3;++j) {
        uint64_t a[3],b[3];
        assert(!rt_read_unique_row(s,a,&rows,j,layout,0) && !rt_read_unique_row(s,b,&clone,j,layout,0));
        assert(a[0]==j && b[0]==j);
        assert((a[1]==b[1])==(j==1) && a[2]!=b[2]);
        assert(!memcmp((void *)(uintptr_t)a[1],(void *)(uintptr_t)b[1],TEXT_PREFIX+1));
        assert(!memcmp((void *)(uintptr_t)a[2],(void *)(uintptr_t)b[2],TEXT_PREFIX+2));
    }
    Allocation *before=clone.allocation;
    size_t used=s->heap;
    s->limit=used;
    assert(rt_clone_native_header_rows(s,&clone,&rows,layout)==ERROR && clone.allocation==before && s->heap==used);
    rt_catch_discard(s);
    s->limit=used+allocated_bytes(rows.allocation);
    assert(rt_clone_native_header_rows(s,&clone,&rows,layout)==ERROR && clone.allocation==before && s->heap==used);
    rt_catch_discard(s);
    s->limit=MAX_HEAP;
    // The independent tail uses exactly the same packed columns, but its
    // static literal has moved from row one to row zero.
    _Alignas(RowLayout) unsigned char snapshot_metadata[sizeof(metadata)];
    memcpy(snapshot_metadata,metadata,sizeof(metadata));
    RowLayout *snapshot_layout=(RowLayout *)(void *)snapshot_metadata;
    RowLeaf *snapshot_leaves=(RowLeaf *)(void *)(snapshot_layout->columns+3);
    snapshot_leaves[1].shape=NATIVE_ROW_HEADER_OWNER|1u;
    PackedList tail={0};
    uint64_t packet[]={1,0,(uintptr_t)layout,(uintptr_t)snapshot_layout};
    assert(!rt_snapshot_native_header_rows(s,&tail,&rows,packet,LIST|OMIT_END));
    assert(tail.length==2);
    uint64_t first[3], second[3], source_first[3], source_second[3];
    assert(!rt_read_unique_row(s,first,&tail,0,snapshot_layout,0));
    assert(!rt_read_unique_row(s,second,&tail,1,snapshot_layout,0));
    assert(!rt_read_unique_row(s,source_first,&rows,1,layout,0));
    assert(!rt_read_unique_row(s,source_second,&rows,2,layout,0));
    assert(first[0]==1 && second[0]==2 && first[1]==source_first[1] &&
           second[1]!=source_second[1] && first[2]!=source_first[2] && second[2]!=source_second[2]);
    assert(!memcmp((void *)(uintptr_t)second[1],(void *)(uintptr_t)source_second[1],TEXT_PREFIX+1));
    assert(!memcmp((void *)(uintptr_t)first[2],(void *)(uintptr_t)source_first[2],TEXT_PREFIX+2));
    used=s->heap;
    Allocation *held_tail=tail.allocation;
    for (unsigned stage=0;stage<3;++stage) {
        size_t extra=stage ? allocated_bytes(tail.allocation) : 0;
        if (stage==2) extra+=allocated_bytes(whole_text_owner((unsigned char *)(uintptr_t)second[1]));
        s->limit=used+extra;
        assert(rt_snapshot_native_header_rows(s,&tail,&rows,packet,LIST|OMIT_END)==ERROR &&
               tail.allocation==held_tail && tail.length==2 && rows.length==3 && s->heap==used);
        rt_catch_discard(s);
    }
    s->limit=MAX_HEAP;
    rt_drop_native_header_rows(&tail,snapshot_layout);
    rt_move_native_header_rows(&clone,&rows,layout);
    assert(!rows.allocation && !rows.length && clone.length==3);
    rt_drop_native_header_rows(&clone,layout);
    assert(!clone.allocation && !s->heap);
}

static RowLayout *sample_layout(unsigned block) {
    RowLayout *layout = calloc(1, row_layout_size(3, 4));
    assert(layout);
    unsigned second = block ? (block + 7) & ~7u : 1;
    unsigned span = block ? block : 1;
    *layout = (RowLayout){block, second + 48 * span, 3, 4, 8, 1, 0};
    layout->columns[0] = (RowColumn){0, 1, 0, 1, 1};
    layout->columns[1] = (RowColumn){second, 16, 1, 2, 8};
    layout->columns[2] = (RowColumn){second + 16 * span, 32, 3, 1, 8};
    RowLeaf *leaves = (RowLeaf *)(void *)(layout->columns + 3);
    leaves[0] = (RowLeaf){U8, 0, 0, 0};
    leaves[1] = (RowLeaf){I32, 1, 0, 0};
    leaves[2] = (RowLeaf){F64, 1, 8, 0};
    leaves[3] = (RowLeaf){STR, 2, 0, 0};
    return layout;
}

static void inline_fields(State *s) {
    RowLayout *layout = calloc(1, row_layout_size(3, 3));
    assert(layout);
    *layout = (RowLayout){1, 56, 3, 3, 8, 1, 17};
    layout->columns[0] = (RowColumn){0, 3, 0, 1, 1};
    layout->columns[1] = (RowColumn){8, 16, 1, 1, 8};
    layout->columns[2] = (RowColumn){24, 32, 2, 1, 8};
    RowLeaf *leaves = (RowLeaf *)(void *)(layout->columns + 3);
    leaves[0] = (RowLeaf){U8 | LIST, 0, 0, 3};
    leaves[1] = (RowLeaf){STR, 1, 0, 5};
    leaves[2] = (RowLeaf){STR, 2, 0, 0};
    Value list = {0}, row[] = {literal("abc"), literal("xyz"), {0}}, out[3] = {0};
    assert(!allocate_value(s, &row[2], 1, STR));
    row[2].length = 1;
    memcpy(data(row[2]), "k", 2);
    assert(!rt_rows_new(s, &list, layout, NULL, 2));
    assert(!rt_rows_append(s, &list, row));
    row[1] = literal("invalid");
    assert(rt_rows_append(s, &list, row) == PANIC && s->problem == P_INDEX);
    assert(list.length == 1 && reference_count(row[2].owner) == 2);
    rt_catch(s, NULL);
    row[0] = literal("def");
    row[1] = literal("other");
    assert(!rt_rows_append(s, &list, row));
    Value index = number(0);
    assert(!rt_rows_get(s, out, &list, &index, 0));
    assert(out[0].owner == list.owner && out[1].owner == list.owner && reference_count(list.owner) == 3);
    assert(out[0].length == 3 && !memcmp(data(out[0]), "abc", 3));
    assert(out[1].length == 3 && !memcmp(data(out[1]), "xyz", 4));
    for (int j = 0; j < 3; ++j) replace(&out[j], (Value){0});
    size_t limit = s->limit;
    s->limit = s->heap;
    assert(rt_rows_remove(s, out, &list, &index, 0) == ERROR && s->problem == E_MEMORY);
    assert(!out[0].bits && list.length == 2);
    rt_catch(s, NULL);
    s->limit = limit;
    assert(!rt_rows_remove(s, out, &list, &index, 0));
    assert(list.length == 1 && out[0].owner == out[1].owner && out[0].owner != list.owner);
    release(list);
    release(row[2]);
    assert(!memcmp(data(out[0]), "abc", 3) && !memcmp(data(out[1]), "xyz", 4));
    assert(reference_count(out[2].owner) == 1 && data(out[2])[0] == 'k');
    for (int j = 0; j < 3; ++j) release(out[j]);
    assert(!s->heap);
    free(layout);
}

static void stacked_rows(State *s, unsigned block) {
    RowLayout *layout = sample_layout(block);
    RowLayout *other = sample_layout(block ? 0 : 8);
    _Alignas(16) unsigned char storage[1024], buffer[1024];
    assert(row_payload(layout, 9) < sizeof(storage));
    assert(row_payload(other, 7) < sizeof(buffer));
    memset(storage, 0xa5, sizeof(storage));
    memset(buffer, 0xa5, sizeof(buffer));
    memcpy(storage, &layout, sizeof(layout));
    memcpy(buffer, &other, sizeof(other));
    Value text = {0}, fields[36], packed = {0}, slice = {0}, mixed = {0};
    assert(!allocate_value(s, &text, 2, STR));
    text.length = 2;
    memcpy(data(text), "ok", 3);
    for (unsigned j = 0; j < 9; ++j) {
        fields[4 * j] = number(j);
        fields[4 * j + 1] = number(9 - j);
        fields[4 * j + 2] = number(bits_real(j + 0.25));
        fields[4 * j + 3] = text;
    }
    uint64_t info = (UINT64_C(9) << 32) | (9 << 8) | LIST;
    assert(!rt_stack_rows(s, &packed, fields, storage, info, 0));
    assert(borrowed_rows(packed) && packed.length == 9 && storage[row_payload(layout, 9)] == 0xa5);
    assert(!rt_view_words(s, &slice, &packed, (int64_t[]){2, 7}, LIST));
    assert(borrowed_rows(slice) && slice.length == 5 && first_row(slice) == 2);
    Value inputs[9];
    memcpy(inputs, fields + 4, 4 * sizeof(Value));
    inputs[4] = slice;
    memcpy(inputs + 5, fields + 12, 4 * sizeof(Value));
    info = (UINT64_C(7) << 32) | (3 << 8) | LIST;
    assert(rt_stack_rows(s, &mixed, inputs, buffer, info - (UINT64_C(2) << 32), 2));
    assert(s->problem == P_STACK && !mixed.bits && text.owner->references == 1);
    rt_catch(s, NULL);
    assert(!rt_stack_rows(s, &mixed, inputs, buffer, info, 2));
    assert(borrowed_rows(mixed) && mixed.length == 7 && buffer[row_payload(other, 7)] == 0xa5);
    assert(text.owner->references == 1);
    assert(!rt_rows_clone(s, &mixed, &mixed));
    assert(mixed.owner && text.owner->references == 8);
    memset(storage, 0, sizeof(storage));
    memset(buffer, 0, sizeof(buffer));
    release(packed);
    release(slice);
    release(text);
    Value result[4] = {0};
    for (unsigned j = 0; j < 7; ++j) {
        Value index = number(j);
        unsigned expected = j == 0 ? 1 : j == 6 ? 3 : j + 1;
        assert(!rt_rows_get(s, result, &mixed, &index, 0));
        assert(result[0].bits == expected && result[1].bits == 9 - expected);
        assert(real_bits(result[2].bits) == expected + 0.25 && !memcmp(data(result[3]), "ok", 3));
    }
    release(result[3]);
    release(mixed);
    assert(!s->heap);
    free(layout);
    free(other);
}

static void record_lists(State *s, unsigned block, bool reordered) {
    enum { N = 4096 };
    RowLayout *layout = sample_layout(block);
    if (reordered) {
        assert(block == 1);
        layout->columns[0].offset = 48;
        layout->columns[1].offset = 0;
        layout->columns[2].offset = 16;
    }
    assert(row_payload(layout, SIZE_MAX) == SIZE_MAX);
    assert(row_payload(layout, MAX_LENGTH) == SIZE_MAX);
    assert(row_payload(layout, 0) == 0);
    Value list = {0}, row[4] = {0}, out[4] = {0};
    assert(!rt_rows_new(s, &list, layout, NULL, 0));
    assert(!list.owner && !s->heap);
    assert(!allocate_value(s, row + 3, 3, STR));
    row[3].length = 3;
    memcpy(data(row[3]), "row", 4);
    for (int j = 0; j < N; ++j) {
        row[0] = number((uint8_t)j);
        row[1] = number((uint64_t)-j);
        row[2] = number(bits_real(j + 0.25));
        assert(!rt_rows_append(s, &list, row));
        assert(list.length == j + 1 && managed_count(list.owner) == (size_t)list.length);
        assert(row[3].owner->references == (unsigned)j + 2);
    }
    assert(direct_block(list.owner) && managed_layout(list.owner) == layout);
    size_t capacity = row_capacity(layout, payload_bytes(list.owner));
    assert(stored_capacity(list.owner) == capacity);
    assert(capacity >= N && row_payload(layout, capacity) <= payload_bytes(list.owner));
    for (unsigned j = 0; j < N; ++j) {
        size_t begin = block ? (j / block) * layout->pitch : 0;
        size_t lane = block ? j % block : j;
        size_t first = reordered ? 48 : 0;
        size_t second = reordered ? 0 : block ? (block + 7) & ~7u : capacity;
        const unsigned char *p = data(list) + begin;
        int32_t x;
        memcpy(&x, p + second + 16 * lane, sizeof(x));
        assert(p[first + lane] == (uint8_t)j && x == -(int32_t)j);
        Value index = number(j);
        assert(!rt_rows_get(s, out, &list, &index, 0));
        assert(out[0].bits == (uint8_t)j && signed_bits(out[1].bits) == -(int64_t)j);
        assert(real_bits(out[2].bits) == j + 0.25 && out[3].owner == row[3].owner);
        replace(out + 3, number(0));
    }
    Value view = {0}, copy = {0};
    assert(!rt_view_words(s, &view, &list, (int64_t[]){1, N / 2 + 1}, LIST));
    assert(view.length == N / 2 && view.stride == 1 && view.owner == list.owner);
    s->limit = s->heap;
    Value current = view, first = number(0), last = number((uint64_t)-1);
    assert(rt_rows_set(s, &view, row, &last, RELATIVE) == ERROR && s->problem == E_MEMORY);
    assert(!memcmp(&current, &view, sizeof(view)) && s->heap == s->limit);
    rt_catch(s, NULL);
    s->limit = MAX_HEAP;
    assert(!rt_rows_clone(s, &copy, &view) && copy.owner != view.owner);
    assert(!rt_rows_reverse(s, &view) && view.owner != list.owner);
    assert(row[3].owner->references == 2 * N + 1);
    assert(!rt_rows_get(s, out, &view, &first, 2 * ROW_COLUMN));
    assert(signed_bits(out[0].bits) == -N / 2 && real_bits(out[1].bits) == N / 2 + 0.25);
    assert(!rt_rows_get(s, out, &copy, &last, RELATIVE | 2 * ROW_COLUMN));
    assert(signed_bits(out[0].bits) == -N / 2);
    Value index = number(17), change[] = {number(42), number(bits_real(-0.75))};
    assert(!rt_rows_set(s, &view, change, &index, 2 * ROW_COLUMN));
    assert(!rt_rows_insert(s, &view, row, &index, 0));
    assert(!rt_rows_remove(s, out, &view, &index, 0));
    assert(out[1].bits == row[1].bits && out[3].owner == row[3].owner);
    assert(!rt_rows_remove(s, out, &view, &index, 0));
    assert(out[1].bits == 42 && real_bits(out[2].bits) == -0.75);
    replace(out + 3, number(0));
    assert(!rt_rows_extend(s, &view, &view));
    assert(!rt_rows_extend(s, &view, &copy));
    assert(view.length == 3 * N / 2 - 2);
    assert(!rt_rows_remove(s, out, &view, NULL, ROW_LAST));
    assert(signed_bits(out[1].bits) == -N / 2);
    replace(out + 3, number(0));
    rt_rows_clear(s, &view);
    rt_rows_clear(s, &copy);
    assert(!view.owner && !copy.owner && row[3].owner->references == N + 1);
    Value order = {0};
    assert(!rt_rows_order(s, &order, &list, NULL, 1));
    uint32_t *indices = (uint32_t *)(void *)data(order);
    assert(order.stride == 4 && order.length == N);
    for (unsigned i = 0; i < N; ++i) assert(indices[i] == i);
    indices[2] = N;
    assert(rt_rows_sort(s, &list, &order) == PANIC && s->problem == P_INDEX);
    rt_catch(s, NULL);
    for (unsigned i = 0; i < N; ++i) indices[i] = i;
    indices[2] = 0;
    assert(rt_rows_sort(s, &list, &order) == PANIC && s->problem == P_INDEX);
    rt_catch(s, NULL);
    for (unsigned i = 0; i < N; ++i) indices[i] = (37 * i + 7) % N;
    view = retain(list);
    assert(!rt_rows_sort(s, &list, &order));
    assert(list.owner != view.owner && row[3].owner->references == 2 * N + 1);
    for (unsigned i = 0; i < N; ++i) {
        Value offset = number(i);
        unsigned source = (37 * i + 7) % N;
        assert(!rt_rows_get(s, out, &list, &offset, 0));
        assert(out[0].bits == (uint8_t)source && signed_bits(out[1].bits) == -(int64_t)source);
        assert(real_bits(out[2].bits) == source + 0.25 && out[3].owner == row[3].owner);
        assert(!rt_rows_get(s, out, &view, &offset, 0));
        assert(signed_bits(out[1].bits) == -(int64_t)i && real_bits(out[2].bits) == i + 0.25);
    }
    replace(out + 3, number(0));
    release(order);
    release(view);
    RowLayout *other = sample_layout(block ? 0 : 8);
    assert(!rt_rows_new(s, &copy, other, NULL, 0));
    assert(!rt_rows_extend(s, &copy, &list));
    for (unsigned i = 0; i < N; ++i) {
        Value offset = number(i);
        unsigned source = (37 * i + 7) % N;
        assert(!rt_rows_get(s, out, &copy, &offset, 0));
        assert(out[0].bits == (uint8_t)source && signed_bits(out[1].bits) == -(int64_t)source);
        assert(real_bits(out[2].bits) == source + 0.25 && out[3].owner == row[3].owner);
    }
    replace(out + 3, number(0));
    release(copy);
    free(other);
    release(list);
    assert(row[3].owner->references == 1);
    release(row[3]);
    assert(!s->heap);
    free(layout);
}

static void floating_point(State *s) {
    Value text = {0};
    for (int i = 0; i < 12000; ++i) {
        uint64_t bits = random_bits();
        if (i < 6144) bits = ((uint64_t)(i / 3) << 52) + (i % 3) - 1;
        double value = real_bits(bits);
        if (!isfinite(value)) continue;
        Value n = number(bits);
        assert(!rt_format(s, &text, &n, NULL, F64));
        double decoded = strtod((char *)data(text), NULL);
        assert(bits_real(decoded) == bits);
        float small;
        uint32_t low = (uint32_t)bits;
        if (i < 768) low = ((uint32_t)(i / 3) << 23) + (i % 3) - 1;
        else if (i < 6144) low = (uint32_t)random_bits();
        memcpy(&small, &low, sizeof(small));
        if (!isfinite(small)) continue;
        n = number(bits_real((double)small));
        assert(!rt_format(s, &text, &n, NULL, F32));
        float parsed = strtof((char *)data(text), NULL);
        assert(!memcmp(&parsed, &small, sizeof(parsed)));
    }
    release(text);
    assert(!s->heap);
}

void table_tests(State *s);
void sample_tests(void);
void trial_tests(void);
#ifdef QS_THREADS
void thread_heap_tests(void);
#endif

static void quotas(void) {
    assert(quota_bound("max 100000\n", NULL, 8) == 8);
    assert(quota_bound("150000 100000\n", NULL, 8) == 2);
    assert(quota_bound("50000 100000", NULL, 16) == 1);
    assert(quota_bound("100000", "100000\n", 16) == 1);
    assert(quota_bound("-1\n", "100000", 13) == 13);
    assert(quota_bound("123 0", NULL, 9) == 9);
    assert(quota_bound("1 1 2", NULL, 9) == 9);
    assert(quota_bound("1.5 7", NULL, 9) == 9);
    assert(quota_bound("1", NULL, 9) == 9);
    assert(quota_bound("18446744073709551615 18446744073709551614", NULL, 16) == 2);
    assert(quota_bound("18446744073709551617 10000", NULL, 16) == 16);
    for (unsigned n = 1; n < 300000; n += 23) {
        char bytes[48];
        int length = snprintf(bytes, sizeof(bytes), "%u 1377\n", n);
        assert(length > 0 && (size_t)length < sizeof(bytes));
        unsigned needed = (n + 1376) / 1377;
        assert(quota_bound(bytes, NULL, 24) == (needed < 24 ? needed : 24));
    }
}

static void scalar_output(void) {
    int saved = dup(STDOUT_FILENO), ends[2];
    assert(saved >= 0 && !pipe(ends));
    fflush(stdout);
    assert(dup2(ends[1], STDOUT_FILENO) == STDOUT_FILENO && !close(ends[1]));
    State s = {.limit = MAX_HEAP};
    assert(rt_print_word(&s, (uint64_t)INT64_MIN, 1) == OK);
    assert(rt_print_word(&s, UINT64_MAX, 0) == OK);
    assert(rt_print_flag(&s, 1) == OK);
    assert(rt_print_flag(&s, 0) == OK);
    assert(rt_print_float(&s, bits_real(-3.5), 0) == OK);
    assert(rt_print_float(&s, bits_real(1.25), 1) == OK);
    struct { size_t length; unsigned char data[4]; } whole = {3, {'a', 0, 'b', 0}}, empty = {0};
    assert(rt_print_whole(&s, (const unsigned char *)&whole) == OK);
    assert(rt_print_whole(&s, (const unsigned char *)&empty) == OK);
    PackedList xs = {0}, ys = {0}, flags = {0};
    assert(!rt_push_packed(&s, &xs, (uint64_t)-128, LIST | I8));
    assert(!rt_push_packed(&s, &xs, 127, LIST | I8));
    assert(!rt_push_packed(&s, &ys, bits_real(-3.5), LIST | F32));
    assert(!rt_push_packed(&s, &ys, bits_real(1.25), LIST | F32));
    assert(!rt_push_packed(&s, &flags, 0, LIST | BOOL));
    assert(!rt_push_packed(&s, &flags, 1, LIST | BOOL));
    assert(!rt_print_packed_i8(&s, packed_data(&xs), xs.length));
    assert(!rt_print_packed_f32(&s, packed_data(&ys), ys.length));
    assert(!rt_print_packed_bool(&s, packed_data(&flags), flags.length));
    assert(!rt_print_packed_i16(&s, NULL, 0));
#ifdef QS_THREADS
    assert(rt_thread_print_whole_end(&s, (const unsigned char *)&empty) == OK && !s.writing && !s.output_lock);
#endif
    assert(!close(STDOUT_FILENO));
    assert(rt_print_word(&s, 1, 1) == ERROR && s.problem == E_WRITE);
#ifdef QS_THREADS
    assert(!s.writing && !s.output_lock);
#endif
    assert(rt_print_flag(&s, 0) == ERROR && s.problem == E_WRITE);
    assert(rt_print_float(&s, bits_real(2.5), 0) == ERROR && s.problem == E_WRITE);
    assert(rt_print_whole(&s, (const unsigned char *)&whole) == ERROR && s.problem == E_WRITE);
    assert(rt_print_text_span(&s, (const unsigned char *)"x", 1) == ERROR && s.problem == E_WRITE);
    assert(rt_print_packed_i8(&s, packed_data(&xs), xs.length) == ERROR && s.problem == E_WRITE);
    assert(rt_print_packed_f32(&s, packed_data(&ys), ys.length) == ERROR && s.problem == E_WRITE);
    rt_drop_packed(&xs);
    rt_drop_packed(&ys);
    rt_drop_packed(&flags);
#ifdef QS_THREADS
    assert(!s.writing && !s.output_lock);
#endif
    assert(dup2(saved, STDOUT_FILENO) == STDOUT_FILENO && !close(saved));
    char buffer[128];
    const char expected[] = "-922337203685477580818446744073709551615truefalse-3.51.25a\0b[-128, 127][-3.5, 1.25][false, true][]";
    size_t length = 0;
    ssize_t count;
    while ((count = read(ends[0], buffer + length, sizeof(buffer) - length)) > 0)
        length += (size_t)count;
    assert(!count && !close(ends[0]));
    assert(length == sizeof(expected) - 1 && !memcmp(buffer, expected, length));
    assert(!s.heap);
    shutdown_heap(&s);
}

int main(void) {
    quotas();
    scalar_output();
    foreign_tests();
    frame_limits();
    scalar_call_status();
    receiver_arguments();
    tail_limits();
    word_tail_limits();
    native_text_tail_limits();
    native_collection_tail_limits();
    State s = {.limit = MAX_HEAP};
    size_classes(&s);
    regions(&s);
    database_regions(&s);
    protected_source(&s);
    restricted_input(&s);
    integer_input(&s);
    whole_input(&s);
    whole_text_operations(&s);
    typed_view_lists(&s);
    native_repetitions(&s);
    unique_native_repetitions(&s);
    unique_repetition_transfer(&s);
    scalar_whole_formats(&s);
    native_interpolation_parts(&s);
    native_transcoding(&s);
    native_wide_joins(&s);
    native_wide_predicates(&s);
    native_wide_views(&s);
    native_cases(&s);
    native_reversals(&s);
    native_text_copies(&s);
    independent_native_text_transforms(&s);
    multiple_self_text_spans(&s);
    native_whole_self_parts(&s);
    native_text_edits(&s);
    native_wide_count(&s);
    native_validation(&s);
    native_trims(&s);
    native_replacements(&s);
    whole_text_comparisons(&s);
    borrowed_text_spans(&s);
    borrowed_text_slices(&s);
    diagnostic_payload(&s);
    page_churn(&s);
    direct_growth(&s);
    stack_packs(&s);
    fixed_arrays(&s);
    packed_lists(&s);
    unique_whole_strings(&s);
    unique_scalar_lists(&s);
    unique_header_lists(&s);
    native_header_sort(&s);
    native_header_insert(&s);
    native_nested_lists(&s);
    native_nested_snapshots(&s);
    native_nested_scalar_paths(&s);
    native_nested_mutation(&s);
    unique_plain_rows(&s, 1);
    unique_plain_rows(&s, 0);
    unique_plain_rows(&s, 4);
    unique_static_header_rows(&s, 1);
    unique_static_header_rows(&s, 0);
    unique_static_header_rows(&s, 4);
    unique_owned_header_rows(&s, 1);
    unique_owned_header_rows(&s, 0);
    unique_owned_header_rows(&s, 4);
    recursive_native_rows(&s,1,50000);
    recursive_native_rows(&s,0,200);
    recursive_native_rows(&s,4,200);
    packed_list_layout(&s);
    scalar_list_search();
    scalar_list_mutations();
    scalar_list_extend_sort();
    scalar_list_compare();
    compact_slices();
    compact_slice_mutations();
    compact_slice_last_use();
    contiguous_nested_slices();
    borrowed_subviews();
    nested_lists(&s);
    table_tests(&s);
    sample_tests();
    trial_tests();
    inline_fields(&s);
    stacked_rows(&s, 1);
    stacked_rows(&s, 0);
    stacked_rows(&s, 8);
    record_lists(&s, 1, false);
    record_lists(&s, 1, true);
    record_lists(&s, 0, false);
    record_lists(&s, 8, false);
    dynamic_views(&s);
    vector_tails(&s);
    native_group_layout();
    scoped_unwind();
    owned_diagnostic_unwind();
    linked_nodes();
    linked_contents();
    split_sums();
    search_views(&s);
    whole_search(&s);
    raw_span_sorting(&s);
    sorting(&s);
    stress(&s);
    refusal(&s);
    ownership(&s);
    text_growth(&s);
    unicode_scalars();
    text_edits(&s);
    floating_point(&s);
    shutdown_heap(&s);
    assert(!s.heap && !s.mapped && !s.stack);
#ifdef QS_THREADS
    assert(!s.team_mapped && !s.direct);
    thread_heap_tests();
#endif
    puts("Allocator, ownership, limits and float round trips passed");
}
