#include "runtime.h"

static void release_arguments(Value *exchange) {
    for (int64_t j = 1; j <= exchange->length; ++j) release(exchange[j]);
}

int rt_tail_depth(State *s) {
    if (!s->frame->depth_left) return failure(s, s->frame->limits->depth_reason);
    --s->frame->depth_left;
    return OK;
}

int rt_tail_begin(State *s, Value *dst, Value *args, TailEntry fn, unsigned slots) {
    if (!slots || slots > MAX_STACK / SLOT_SIZE) return failure(s, P_STACK);
    size_t bytes = tail_bytes(slots);
    int status = rt_stack_probe(s, bytes);
    if (status) return status;
    s->stack += bytes;
    Value *exchange = __builtin_alloca((size_t)slots * sizeof(Value));
    *exchange = (Value){.bits = slots};
    status = fn(s, dst, args, exchange);
    release_arguments(exchange);
    s->stack -= bytes;
    return status;
}

uint64_t rt_tail_begin_outcome(State *s, Value *dst, Value *args, TypedTailEntry fn, unsigned slots, unsigned char *payload) {
    if (!slots || slots > MAX_STACK / SLOT_SIZE) return (unsigned)failure(s, P_STACK);
    size_t bytes = tail_bytes(slots);
    int refused = rt_stack_probe(s, bytes);
    if (refused) return (unsigned)refused;
    s->stack += bytes;
    Value *exchange = __builtin_alloca((size_t)slots * sizeof(Value));
    *exchange = (Value){.bits = slots};
    uint64_t status = fn(s, dst, args, exchange, payload);
    release_arguments(exchange);
    s->stack -= bytes;
    return status;
}

void rt_tail_enter(Value *frame, Value *args, size_t count, size_t slots, Value *exchange) {
    if (args != exchange + 1 || (size_t)exchange->length != count) {
        rt_enter(frame, args, count, slots);
        return;
    }
    *frame = (Value){0};
    for (size_t j = 0; j < count; ++j) frame[j + 1] = args[j];
    for (size_t j = count + 1; j < slots; ++j) frame[j] = (Value){0};
    exchange->length = 0;
}

int rt_tail_leave(State *s, Value *frame, size_t slots, Value *exchange, Value *args, unsigned count) {
    if (s->tag) return (int)s->tag;
    if (count >= exchange->bits) return failure(s, P_STACK);
    release_arguments(exchange);
    for (unsigned j = 0; j < count; ++j) {
        exchange[j + 1] = args[j];
        args[j] = (Value){0};
    }
    exchange->length = count;
    return rt_leave_plain(s, frame, slots);
}
