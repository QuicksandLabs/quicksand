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


// All incoming and outgoing arguments in this component are scalar
// words. Capacity is fixed by the compiler's closed tail graph.
int rt_word_tail_begin(State *s, uint64_t *dst, const uint64_t *args, WordTailEntry fn, unsigned slots) {
    if (!slots || slots > MAX_STACK / sizeof(uint64_t)) return failure(s, P_STACK);
    size_t capacity = typed_argument_bytes(slots - 1);
    size_t bytes = word_tail_bytes(slots);
    int status = rt_stack_probe(s, bytes);
    if (status) return status;
    s->stack += bytes;
    uint64_t *exchange = __builtin_alloca(capacity);
    status = fn(s, dst, args, exchange);
    s->stack -= bytes;
    return status;
}

int rt_word_tail_leave(State *s, Value *frame, size_t slots) {
    if (s->tag) return (int)s->tag;
    return slots ? rt_leave_plain(s, frame, slots) : rt_leave_empty(s);
}


// The exchange holds only native argument words. The payload and
// diagnostic destinations are borrowed from the original caller and
// bypass the entire sibling chain unchanged.
int rt_native_outcome_tail_begin(State *s, uint64_t *dst, const uint64_t *args,
                                 NativeOutcomeTailEntry fn, unsigned char *payload,
                                 const NativeDiagnosticTarget *diagnostics, unsigned slots) {
    if (!slots || slots > MAX_STACK / sizeof(uint64_t)) return failure(s, P_STACK);
    size_t capacity = typed_argument_bytes(slots - 1);
    size_t bytes = native_outcome_tail_bytes(slots);
    int status = rt_stack_probe(s, bytes);
    if (status) return status;
    s->stack += bytes;
    uint64_t *exchange = __builtin_alloca(capacity);
    status = fn(s, dst, args, exchange, payload, diagnostics);
    s->stack -= bytes;
    return status;
}

// The compiler fixes a homogeneous array of whole-text owner cells after
// the raw argument words. A tail entry moves each cell after frame reserve;
// a failed reserve leaves its cell for this single exchange destructor.
// No per-value ownership discriminator or retain is used.
int rt_native_text_outcome_tail_begin(State *s, uint64_t *dst, const uint64_t *args,
                                     NativeOutcomeTailEntry fn, unsigned char *payload,
                                     const NativeDiagnosticTarget *diagnostics, unsigned layout) {
    unsigned slots = layout & 65535u, count = layout >> 16;
    if (!slots || !count || count > 64 || slots > MAX_STACK / sizeof(uint64_t) - count)
        return failure(s, P_STACK);
    size_t capacity = typed_argument_bytes((size_t)slots - 1 + count);
    size_t bytes = native_owned_text_tail_bytes(slots, count);
    int status = rt_stack_probe(s, bytes);
    if (status) return status;
    s->stack += bytes;
    uint64_t *exchange = __builtin_alloca(capacity);
    unsigned char **owners = (unsigned char **)(exchange + slots - 1);
    for (unsigned j = 0; j < count; ++j) owners[j] = NULL;
    status = fn(s, dst, args, exchange, payload, diagnostics);
    for (unsigned j = 0; j < count; ++j) rt_drop_unique_whole_text(owners + j);
    s->stack -= bytes;
    return status;
}

/* Raw argument words are followed by actual, statically assigned owner
 * cells. An entry takes list cells only after its frame is established.
 * Text arguments borrow the current generation until the next edge has
 * prepared its independent replacement. Release cells left by an entry
 * failure, or by the last frame, without a dynamic ownership bitmap. */
int rt_native_collection_outcome_tail_begin(State *s,uint64_t *dst,const uint64_t *args,
                                     NativeOutcomeTailEntry fn,unsigned char *payload,
                                     const NativeDiagnosticTarget *diagnostics,unsigned layout) {
    unsigned slots=layout&65535u,texts=(layout>>16)&255u,lists=layout>>24;
    unsigned owners=texts+2*lists;
    if (!slots || !owners || texts>64 || lists>64 || slots>MAX_STACK/sizeof(uint64_t)-owners)
        return failure(s,P_STACK);
    size_t capacity=typed_argument_bytes((size_t)slots-1+owners);
    size_t bytes=native_owned_text_tail_bytes(slots,owners);
    int status=rt_stack_probe(s,bytes);
    if (status) return status;
    s->stack+=bytes;
    uint64_t *exchange=__builtin_alloca(capacity);
    unsigned char **text_owners=(unsigned char **)(exchange+slots-1);
    PackedList *list_owners=(PackedList *)(void *)(exchange+slots-1+texts);
    for (unsigned j=0;j<texts;++j) text_owners[j]=NULL;
    for (unsigned j=0;j<lists;++j) list_owners[j]=(PackedList){0};
    status=fn(s,dst,args,exchange,payload,diagnostics);
    for (unsigned j=0;j<texts;++j) rt_drop_unique_whole_text(text_owners+j);
    for (unsigned j=0;j<lists;++j) rt_drop_unique_packed(list_owners+j);
    s->stack-=bytes;
    return status;
}
