#include "task_reason.h"
#include "cleanup_order.h"
#include "launch.h"

_Static_assert(offsetof(State, machine) == MACHINE_OFFSET, "machine state offset");
_Static_assert(offsetof(State, facilities) == FACILITIES_OFFSET, "CPU facilities offset");
_Static_assert(offsetof(State, targets) == TARGETS_OFFSET, "CPU target table offset");

#ifdef QS_THREADS
_Static_assert(offsetof(State, spawn) == THREAD_SPAWN_OFFSET, "thread spawn offset");
_Static_assert(offsetof(State, join) == THREAD_JOIN_OFFSET, "thread join offset");
enum { STATE_EXTRA = THREAD_STATE_BYTES };
#else
enum { STATE_EXTRA = 0 };
#endif

_Static_assert(offsetof(State, stack) == STACK_OFFSET + STATE_EXTRA, "stack usage offset");
_Static_assert(offsetof(State, stack_limit) == STACK_LIMIT_OFFSET + STATE_EXTRA, "stack ceiling offset");
_Static_assert(offsetof(State, frame) == FRAME_OFFSET + STATE_EXTRA, "active frame offset");
_Static_assert(offsetof(Frame, stack_limit) == FRAME_LIMIT_OFFSET, "active stack ceiling offset");

void release(Value v) {
    Allocation *p = v.owner;
    if (!p || !drop_reference(p)) return;
    if (p->extent & MANAGED_LIST) {
        const RowLayout *layout = managed_layout(p);
        if (layout) release_rows(p, layout);
        else {
            size_t count = managed_count(p);
            Value *items = (Value *)(void *)(p->data + MANAGED_PREFIX);
            for (size_t i = 0; i < count; ++i) release(items[i]);
        }
    }
    reclaim(p);
}

__attribute__((noinline)) void rt_release_reason_payload(const ReasonPayload *reason) {
#ifdef QS_TEST_NATIVE_REASON_RELEASE
    // The direct C test executable links every runtime variant, unlike
    // a Quicksand image whose reason release relocation is specialized.
    // Exercise the actual inclusive native cleanup helper in that test.
    rt_release_reason_owned_recursive_collection_rows_native(reason);
#else
    release_legacy_reason(reason);
#endif
}

void rt_release_reason_owned_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) {
        release_legacy_reason(reason);
        return;
    }
    drop_native_text_fields(*reason, release_unique_whole_text);
}

void rt_release_reason_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE) drop_native_text_fields(*reason, release_unique_whole_text);
}

// Linked only when the final image cannot produce a custom outcome.
void rt_release_reason_code(const ReasonPayload *reason) { (void)reason; }

void rt_release_reason_header(const ReasonPayload *reason) {
    if (reason->count_or_owned) release_whole_text((unsigned char *)reason->address);
}

void release_whole_text(unsigned char *header) {
    Allocation *owner = whole_text_owner(header);
    if (owner && drop_reference(owner)) reclaim(owner);
}

void rt_drop_whole_text(unsigned char **header) {
    release_whole_text(*header);
    *header = NULL;
}

void rt_copy_whole_text(unsigned char **dst, unsigned char **src) {
    if (dst == src) return;
    unsigned char *header = *src;
    retain_reference(whole_text_owner(header));
    release_whole_text(*dst);
    *dst = header;
}

void rt_move_whole_text(unsigned char **dst, unsigned char **src) {
    if (dst == src) return;
    unsigned char *header = *src;
    *src = NULL;
    release_whole_text(*dst);
    *dst = header;
}

void replace(Value *slot, Value v) {
    release(*slot);
    *slot = v;
}

typedef struct {
    const char *bytes;
    size_t length;
} ReasonText;

static __attribute__((noinline)) ReasonText reason_text(unsigned problem) {
    return (ReasonText){reason_name(problem), reason_name_length(problem)};
}

__attribute__((noinline)) Value rt_reason_view(unsigned problem, const ReasonPayload *payload) {
    if (custom_reason(problem)) return reason_payload_value(payload);
    ReasonText text = reason_text(problem);
    return bytes(text.bytes, (int64_t)text.length);
}

Value rt_reason_view_native_checked(unsigned problem, const ReasonPayload *payload) {
    if (payload->form == REASON_NATIVE) __builtin_trap();
    if (custom_reason(problem)) return reason_payload_value(payload);
    ReasonText text = reason_text(problem);
    return bytes(text.bytes, (int64_t)text.length);
}

Value rt_reason_view_code(unsigned problem, const ReasonPayload *payload) {
    (void)payload;
    ReasonText text = reason_text(problem);
    return bytes(text.bytes, (int64_t)text.length);
}

Value rt_reason_view_header(unsigned problem, const ReasonPayload *payload) {
    if (!custom_reason(problem)) return rt_reason_view_code(problem, payload);
    const unsigned char *header = payload->address;
    if (!header) return (Value){0};
    Value text = bytes(header + TEXT_PREFIX, (int64_t)whole_text_length(header));
    if (payload->count_or_owned) text.owner = whole_text_owner(header);
    return text;
}

int rt_fail_code_only(State *s, Reason problem) {
    s->problem = problem;
    s->tag = families(1u << problem);
    return (int)s->tag;
}

int rt_fail_code(State *s, Reason problem) {
    if (custom_reason(s->problem)) replace_reason_payload(&s->reason, (ReasonPayload){0});
    s->problem = problem;
    s->tag = families(1u << problem);
    return (int)s->tag;
}

ScalarCallResult rt_fail_code_scalar(State *s, Reason problem) {
    return (ScalarCallResult){.status = (unsigned)rt_fail_code(s, problem)};
}

int allocate_value(State *s, Value *dst, size_t length, Type type) {
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    bool list = type & LIST;
    size_t stride = list ? element_bytes(element(type)) : text_width(type);
    if (list && !length) {
        replace(dst, (Value){.stride = (int64_t)stride});
        return OK;
    }
    bool managed = stride == sizeof(Value);
    size_t prefix = managed ? MANAGED_PREFIX : list ? 0 : TEXT_PREFIX;
    Allocation *p = acquire(s, (length + !list) * stride + prefix);
    if (!p) return failure(s, E_MEMORY);
    if (managed) {
        p->extent |= MANAGED_LIST;
        set_managed_count(p, 0);
        set_stored_capacity(p, 0);
        set_managed_layout(p, NULL);
    }
    if (!list) {
        __builtin_memcpy(p->data, &length, TEXT_PREFIX);
        if (stride == 2) store_unit16(p->data + prefix + length * 2, 0);
        else p->data[prefix + length] = 0;
    }
    Value v = {.bits = (uintptr_t)(p->data + prefix), .owner = p, .stride = (int64_t)stride};
    replace(dst, v);
    return OK;
}

int duplicate(State *s, Value *dst, Value source, size_t capacity, Type list) {
    Value fresh = {0};
    if (capacity < (size_t)source.length) capacity = (size_t)source.length;
    if (allocate_value(s, &fresh, capacity, list)) return ERROR;
    fresh.length = source.length;
    size_t width=(list&LIST)?element_bytes(element(list)):text_width(list);
    move_bytes(data(fresh),data(source),(size_t)source.length*width);
    if (fresh.owner && width==sizeof(Value)) {
        set_managed_count(fresh.owner, (size_t)fresh.length);
        Allocation *original = source.owner;
        if (original && dst->owner == original && exclusive_owner(original) &&
            data(source) == original->data + MANAGED_PREFIX &&
            managed_count(original) == (size_t)source.length) {
            set_managed_count(original, 0);
        } else {
            for (int64_t i = 0; i < fresh.length; ++i) retain(*item(fresh, i));
        }
    }
    if (!(list & LIST)) terminate_units(fresh, text_width(list));
    replace(dst, fresh);
    return OK;
}

typedef struct {
    uintptr_t stack;
    Launch layout;
} Startup;

_Static_assert(sizeof(Startup) == 16 && offsetof(Startup, layout) == 8, "two startup result registers");

static Startup startup(unsigned flags, unsigned slots) {
    size_t size = (flags & ~(STACK_GRANULE - 1u)) + STACK_RECOVERY;
    size_t extra = (size_t)slots * sizeof(uintptr_t) + (flags & START_READER ? INPUT_BYTES : 0);
    long bytes = (long)(size + extra);
    long base = linux_call(9, 0, bytes + STACK_GRANULE, 0, 34, -1, 0);
    if (base < 0 || linux_call(10, base + STACK_GRANULE, bytes, 3, 0, 0, 0) < 0) {
        write_all(2, literal("panic at line 0: StackOverflow\n"));
        return (Startup){0};
    }
    return (Startup){(uintptr_t)base + STACK_GRANULE + size, {flags, slots}};
}

Startup rt_startup(unsigned flags) {
    return startup(flags, 0);
}

Startup rt_target_startup(unsigned flags, unsigned slots) {
    return startup(flags, slots);
}

static inline size_t stack_ceiling(State *s) {
    if (s->frame) return s->frame->stack_limit;
    return s->stack_limit ? s->stack_limit : MAX_STACK;
}

static inline void push_frame(State *s, size_t size, Frame *frame, const Limits *limits,
                              size_t ceiling, unsigned depth_left) {
    *frame = (Frame){s->frame, limits, ceiling, *heap_limit(s), 0, (uint32_t)s->stack, depth_left};
    s->frame = frame;
    s->stack += size;
}

int rt_stack_probe(State *s, size_t size) {
    size_t ceiling = stack_ceiling(s);
    if (s->stack > ceiling || size > ceiling - s->stack) return failure(s, P_STACK);
    return OK;
}

ScalarCallResult rt_stack_probe_scalar(State *s, size_t size) {
    return (ScalarCallResult){.status = (unsigned)rt_stack_probe(s, size)};
}

int rt_reserve_default(State *s, size_t size, Frame *frame) {
    size_t ceiling = stack_ceiling(s);
    if (s->stack > ceiling || size > ceiling - s->stack) return failure(s, P_STACK);
    push_frame(s, size, frame, NULL, ceiling, 0);
    return OK;
}

int rt_reserve(State *s, size_t size, Frame *frame, const Limits *limits) {
    size_t ceiling = stack_ceiling(s);
    if (s->stack > ceiling) return failure(s, P_STACK);
    unsigned remaining = limits->depth;
    if (remaining != UINT32_MAX) {
        for (Frame *p = s->frame; p; p = p->parent) {
            if (p->limits != limits) continue;
            remaining = p->depth_left;
            break;
        }
        if (!remaining) return failure(s, limits->depth_reason);
        --remaining;
    }
    if (limits->stack < ceiling - s->stack) ceiling = s->stack + limits->stack;
    if (size > ceiling - s->stack) return failure(s, P_STACK);
#ifdef QS_THREADS
    if (limits->heap != UINT32_MAX && !s->region) drain_heap(s);
    if (s->share && !s->region) {
        push_frame(s, size, frame, limits, ceiling, remaining);
        if (limits->heap != UINT32_MAX && !share_child(s, limits->heap)) {
            s->frame = frame->parent;
            s->stack -= size;
            return failure(s, E_MEMORY);
        }
        return OK;
    }
#endif
    push_frame(s, size, frame, limits, ceiling, remaining);
    size_t available = available_heap(s);
    if (limits->heap < available) *heap_limit(s) -= available - limits->heap;
    return OK;
}

void rt_enter(Value *frame, Value *args, size_t count, size_t slots) {
    for (size_t i = 0; i < slots; ++i) frame[i] = (Value){0};
    for (size_t i = 0; i < count; ++i) frame[i + 1] = retain(args[i]);
}

void rt_take_arguments(Value *frame, Value *args, size_t count, size_t slots) {
    *frame = (Value){0};
    for (size_t i = 0; i < count; ++i) {
        frame[i + 1] = args[i];
        args[i] = (Value){0};
    }
    for (size_t i = count + 1; i < slots; ++i) frame[i] = (Value){0};
}

void rt_track(State *s, Duty *node, void *payload, CleanupEntry cleanup) {
    duty_track(&s->frame->duties, node, payload, cleanup);
}

void rt_consume(State *s, Duty *node) {
    duty_consume(&s->frame->duties, node);
}

void begin_cleanup(State *s, CleanupState *saved) {
    saved->primary = (Diagnostic){s->tag, s->line, s->problem, false, s->reason};
    saved->secondary = s->secondary;
    s->tag = OK;
    s->problem = R_OK;
    s->reason = (ReasonPayload){0};
    s->secondary = (Diagnostic){0};
    s->stack += CLEANUP_RESERVE;
}

void end_cleanup(State *s, CleanupState *saved, int status) {
    Diagnostic *primary = &saved->primary, *secondary = &saved->secondary;
    s->stack -= CLEANUP_RESERVE;
    if (status) {
        Diagnostic failure = {s->tag, s->line, s->problem, s->secondary.tag != 0, s->reason};
        release_reason_payload(&s->secondary.reason);
        merge_cleanup_diagnostic(primary, secondary, &failure, status, release_reason_payload);
    }
    s->tag = primary->tag;
    s->line = primary->line;
    s->problem = primary->problem;
    s->reason = primary->reason;
    s->secondary = *secondary;
}

void cleanup_entry(State *s, CleanupEntry run, void *payload) {
    CleanupState saved;
    begin_cleanup(s, &saved);
    int status = run(s, NULL, payload);
    end_cleanup(s, &saved, status);
}

static void cleanup(State *s, Duty *stop) {
    while (s->frame->duties != stop) {
        Duty item = duty_pop(&s->frame->duties);
        cleanup_entry(s, item.cleanup, item.payload);
    }
}

void rt_unwind(State *s, Duty *checkpoint) {
    cleanup(s, checkpoint);
}

static inline __attribute__((always_inline)) int leave_frame(State *s) {
#ifdef QS_THREADS
    if (__builtin_expect(s->share != NULL, 0)) {
        if (s->share->frame == s->frame) share_leave(s);
        if (s->share) goto kept;
    }
#endif
    *heap_limit(s) = s->frame->previous_heap;
#ifdef QS_THREADS
kept:
#endif
    s->stack = s->frame->entry_stack;
    s->frame = s->frame->parent;
    return (int)s->tag;
}

int rt_leave_plain(State *s, Value *frame, size_t slots) {
    for (size_t i = 0; i < slots; ++i) release(frame[i]);
    return leave_frame(s);
}

int rt_leave_empty(State *s) {
    return leave_frame(s);
}

int rt_leave_unique_owned(State *s, const void *owned, size_t whole) {
    rt_release_unique_whole_frame(owned, whole);
    return leave_frame(s);
}

int rt_leave_owned(State *s, unsigned char **owned, size_t whole) {
    for (size_t i = 0; i < whole; ++i) release_whole_text(owned[i]);
    return leave_frame(s);
}

int rt_leave(State *s, Value *frame, size_t slots) {
    if (s->tag && s->frame->duties) cleanup(s, 0);
    return rt_leave_plain(s, frame, slots);
}

int rt_leave_whole_plain(State *s, Value *frame, size_t slots, size_t whole) {
    _Static_assert(sizeof(unsigned char *) == WHOLE_SLOT_SIZE, "whole text slots hold one pointer");
    unsigned char **owned = (unsigned char **)(uintptr_t)((uintptr_t)frame + whole_slot_offset(slots, 0));
    for (size_t i = 0; i < whole; ++i) release_whole_text(owned[i]);
    return rt_leave_plain(s, frame, slots);
}

int rt_leave_whole(State *s, Value *frame, size_t slots, size_t whole) {
    if (s->tag && s->frame->duties) cleanup(s, 0);
    return rt_leave_whole_plain(s, frame, slots, whole);
}

int rt_leave_packed_plain(State *s, Value *frame, size_t slots, size_t whole, size_t packed) {
    const void *lists = (const void *)(uintptr_t)((uintptr_t)frame + packed_slot_offset(slots, whole, 0));
    release_packed_frame(lists, packed);
    return rt_leave_whole_plain(s, frame, slots, whole);
}

int rt_leave_packed(State *s, Value *frame, size_t slots, size_t whole, size_t packed) {
    if (s->tag && s->frame->duties) cleanup(s, 0);
    return rt_leave_packed_plain(s, frame, slots, whole, packed);
}

int rt_leave_packed_only(State *s, unsigned char **frame, size_t whole, size_t packed) {
    const void *lists = (const void *)(uintptr_t)((uintptr_t)frame + packed_slot_offset(0, whole, 0));
    release_packed_frame(lists, packed);
    for (size_t i = 0; i < whole; ++i) release_whole_text(frame[i]);
    return leave_frame(s);
}

int rt_fail_static_header(State *s, const unsigned char *header, Reason problem) {
    if (!custom_reason(problem)) return failure(s, problem);
    s->problem = problem;
    s->tag = problem == P_CUSTOM ? PANIC : ERROR;
    replace_reason_payload(&s->reason, reason_header_payload(header, false));
    return (int)s->tag;
}

int rt_fail_owned_header(State *s, const unsigned char *header, Reason problem) {
    if (!custom_reason(problem)) return failure(s, problem);
    ReasonPayload reason = reason_header_payload(header, true);
    retain_reference(whole_text_owner(header));
    s->problem = problem;
    s->tag = problem == P_CUSTOM ? PANIC : ERROR;
    replace_reason_payload(&s->reason, reason);
    return (int)s->tag;
}

/* A terminating local source can transfer its whole-string reference directly.
 * The frame slot is cleared before replacing a previous diagnostic. */
int rt_fail_move_header(State *s, unsigned char **slot, Reason problem) {
    if (!custom_reason(problem)) return failure(s, problem);
    ReasonPayload reason = move_reason_header(slot);
    s->problem = problem;
    s->tag = problem == P_CUSTOM ? PANIC : ERROR;
    replace_reason_payload(&s->reason, reason);
    return (int)s->tag;
}

int rt_fail(State *s, Value *unused, Value *reason, Value *other, unsigned problem) {
    (void)unused;
    (void)other;
    if (problem != P_CUSTOM && problem != E_CUSTOM) return failure(s, problem);
    ReasonPayload payload;
    if (!reason_payload_from_value(*reason, &payload)) return failure(s, E_DENIED);
    retain_reference(reason->owner);
    s->problem = problem;
    s->tag = problem == P_CUSTOM ? PANIC : ERROR;
    replace_reason_payload(&s->reason, payload);
    return (int)s->tag;
}

static inline __attribute__((always_inline)) void clear_caught(State *s) {
    s->reason = (ReasonPayload){0};
    release_reason_payload(&s->secondary.reason);
    s->secondary = (Diagnostic){0};
    s->tag = OK;
    s->problem = R_OK;
}

void rt_catch_discard(State *s) {
    if (custom_reason(s->problem)) release_reason_payload(&s->reason);
    clear_caught(s);
}

/* Closed static-reason images cannot hold a diagnostic owner. Clear
 * their scalar outcome state and publish immutable pointer/count words. */
static inline void clear_caught_static(State *s) {
    s->reason=(ReasonPayload){0};
    s->secondary=(Diagnostic){0};
    s->tag=OK;
    s->problem=R_OK;
}

void rt_catch_code_span(State *s, BorrowedSpan *dst) {
    ReasonText text=reason_text(s->problem);
    *dst=(BorrowedSpan){(const unsigned char *)text.bytes,text.length};
    clear_caught_static(s);
}

void rt_catch_static_header_span(State *s, BorrowedSpan *dst) {
    if (custom_reason(s->problem)) {
        const unsigned char *header=s->reason.address;
        *dst=(BorrowedSpan){header ? header + TEXT_PREFIX : NULL,whole_text_length(header)};
    } else {
        ReasonText text=reason_text(s->problem);
        *dst=(BorrowedSpan){(const unsigned char *)text.bytes,text.length};
    }
    clear_caught_static(s);
}

/* The closed native diagnostic image proves every legacy primary
 * reason is immortal. Unlike a code-only image, a secondary typed
 * outcome can still own fields and must be destroyed. */
void rt_catch_native_header_span(State *s, BorrowedSpan *dst) {
    if (custom_reason(s->problem)) {
        const unsigned char *header = s->reason.address;
        *dst = (BorrowedSpan){header ? header + TEXT_PREFIX : NULL, whole_text_length(header)};
    } else {
        ReasonText text = reason_text(s->problem);
        *dst = (BorrowedSpan){(const unsigned char *)text.bytes, text.length};
    }
    clear_caught(s);
}

void rt_catch_native_static_header(State *s, const unsigned char **dst) {
    // The closed static-reason graph proves custom text already resides
    // in an immortal whole header. No runtime ownership test is needed.
    *dst = custom_reason(s->problem) ? s->reason.address : reason_name_header(s->problem);
    clear_caught(s);
}

void rt_catch(State *s, Value *dst) {
    if (!dst) {
        rt_catch_discard(s);
        return;
    }
    replace(dst, reason_view(s->problem, &s->reason));
    clear_caught(s);
}

void rt_copy(State *s, Value *dst, Value *src) {
    (void)s;
    replace(dst, retain(*src));
}

void rt_move(State *s, Value *dst, Value *src) {
    (void)s;
    if (dst == src) return;
    Value value = *src;
    *src = (Value){0};
    replace(dst, value);
}

void rt_result(State *s, Value *dst, Value *src, unsigned count) {
    if (!dst) return;
    for (unsigned i = 0; i < count; ++i) rt_copy(s, dst + i, src + i);
}

void rt_open_view(State *s, Value *dst, Value *view, Value *unused, unsigned count) {
    (void)unused;
    rt_result(s, dst, (Value *)(uintptr_t)view->bits, count);
}

void rt_text(State *s, Value *dst, const unsigned char *text, Value *unused, uint64_t length) {
    (void)s;
    (void)unused;
    replace(dst, bytes(text, (int64_t)length));
}

void rt_drop(State *s, Value *dst) {
    (void)s;
    replace(dst, (Value){0});
}

int rt_convert(State *s, Value *dst, Value *value, Value *unused, unsigned info) {
    (void)unused;
    uint64_t x;
    if (convert_bits(info & 255, info >> 8, value->bits, &x)) return failure(s, P_CAST);
    replace(dst, number(x));
    return OK;
}

int rt_math(State *s, Value *dst, Value *a, Value *b, unsigned info) {
    uint64_t x = 0;
    Fault fault = calculate(info & 255, info >> 8, a->bits, b->bits, &x);
    if (fault) {
        return failure(s, fault == ZERO_DIVISOR ? P_ZERO : fault == SHIFT_RANGE ? P_SHIFT : P_OVERFLOW);
    }
    replace(dst, number(x));
    return OK;
}

bool write_all(int fd, Value text) {
    return !text.length || rt_output_zf(fd, data(text), (size_t)text.length) > 0;
}

static inline void write_diagnostic_bytes(const void *data, size_t length) {
    rt_output_zf(2, data, length);
}

enum { REPORT_CODES, REPORT_HEADERS, REPORT_VIEWS };
static inline __attribute__((always_inline)) void report_impl(unsigned status, unsigned line, unsigned problem,
                                      const ReasonPayload *payload, unsigned mode) {
    char digits[32];
    size_t n = decimal(digits, line, false);
    if (status == PANIC) write_diagnostic_bytes("panic", 5);
    else if (status == ERROR) write_diagnostic_bytes("err", 3);
    else write_diagnostic_bytes("none", 4);
    write_diagnostic_bytes(" at line ", 9);
    write_diagnostic_bytes(digits, n);
    if (mode != REPORT_CODES && custom_reason(problem)) {
        if (mode == REPORT_HEADERS) {
            size_t length = whole_text_length(payload->address);
            if (length) {
                write_diagnostic_bytes(": ", 2);
                write_diagnostic_bytes(payload->address + TEXT_PREFIX, length);
            }
        } else {
            Value text = reason_payload_value(payload);
            if (text.length) {
                write_diagnostic_bytes(": ", 2);
                write_all(2, text);
            }
        }
    } else {
        ReasonText text = reason_text(problem);
        if (text.length) {
            write_diagnostic_bytes(": ", 2);
            write_diagnostic_bytes(text.bytes, text.length);
        }
    }
    write_diagnostic_bytes("\n", 1);
}

__attribute__((noinline)) void rt_report_reason(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload) {
    report_impl(status, line, problem, payload, REPORT_VIEWS);
}

void rt_report_reason_native_checked(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload) {
    if (payload->form == REASON_NATIVE) __builtin_trap();
    report_impl(status, line, problem, payload, REPORT_VIEWS);
}

void rt_report_code(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload) {
    report_impl(status, line, problem, payload, REPORT_CODES);
}

void rt_report_header(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload) {
    report_impl(status, line, problem, payload, REPORT_HEADERS);
}

static void launch_message(int fd, const char *message, size_t length) {
    rt_output_zf(fd, (const unsigned char *)message, length);
}

static int finish_launch(State *state, const char *test, int status, int code) {
    launch_join(state);
    if (status) {
        rt_report_reason((unsigned)status, state->line, state->problem, &state->reason);
        if (state->secondary.tag) {
            launch_message(2, "secondary ", 10);
            rt_report_reason(state->secondary.tag, state->secondary.line, state->secondary.problem, &state->secondary.reason);
            if (state->secondary.more) launch_message(2, "additional cleanup failures\n", sizeof("additional cleanup failures\n") - 1);
        }
        code = 1;
    }
    if (test) {
        launch_message(1, status ? "FAIL " : "PASS ", 5);
        size_t length = 0;
        while (test[length]) ++length;
        launch_message(1, test, length);
        launch_message(1, "\n", 1);
    }
    if (!launch_release(state)) {
        launch_message(2, "qs: runtime storage imbalance\n", sizeof("qs: runtime storage imbalance\n") - 1);
        return 125;
    }
    return code;
}

static int launch(Entry entry, const char *test, unsigned return_code, Launch layout, Machine *machine,
                  uintptr_t *targets, CpuResolver resolve) {
    State state;
    launch_state(&state, layout, machine, targets, resolve);
    Value result = {0};
    int status = entry(&state, return_code ? &result : NULL, NULL);
    // The only nonvoid entry return is an exit code, never a managed
    // value. No ownership operation is needed even in the legacy ABI.
    return finish_launch(&state, test, status, return_code ? (int)(result.bits & 255) : 0);
}

static int launch_words(WordEntry entry, const char *test, unsigned return_code, Launch layout, Machine *machine,
                        uintptr_t *targets, CpuResolver resolve) {
    State state;
    launch_state(&state, layout, machine, targets, resolve);
    uint64_t result = 0;
    int status = entry(&state, return_code ? &result : NULL, NULL);
    return finish_launch(&state, test, status, return_code ? (int)(result & 255) : 0);
}

int rt_launch(Entry entry, const char *test, unsigned return_code, Launch layout, uintptr_t *targets) {
    return launch(entry, test, return_code, layout, NULL, targets, NULL);
}

int rt_word_launch(WordEntry entry, const char *test, unsigned return_code, Launch layout, uintptr_t *targets) {
    return launch_words(entry, test, return_code, layout, NULL, targets, NULL);
}

static int detected_launch(Entry entry, const char *test, unsigned mode, Launch layout, Machine *machine,
                           uintptr_t *targets, CpuResolver resolve) {
    if (test && mode && !(machine->facilities & mode)) {
        write_all(1, literal("SKIP "));
        write_all(1, literal(test));
        write_all(1, literal("\n"));
        return 0;
    }
    return launch(entry, test, !test && mode, layout, machine, targets, resolve);
}

int rt_dispatch_launch(Entry entry, const char *test, unsigned mode, Launch layout,
                       uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    machine.facilities = cpu_facilities();
    return detected_launch(entry, test, mode, layout, &machine, targets, resolve);
}

int rt_processor_launch(Entry entry, const char *test, unsigned mode, Launch layout,
                        uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_processor(&machine);
    return detected_launch(entry, test, mode, layout, &machine, targets, resolve);
}

int rt_machine_launch(Entry entry, const char *test, unsigned mode, Launch layout,
                      uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_machine(&machine);
    return detected_launch(entry, test, mode, layout, &machine, targets, resolve);
}

int rt_dispatch_word_launch(WordEntry entry, const char *test, unsigned mode, Launch layout,
                            uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    machine.facilities = cpu_facilities();
    return launch_words(entry, test, mode, layout, &machine, targets, resolve);
}

int rt_processor_word_launch(WordEntry entry, const char *test, unsigned mode, Launch layout,
                             uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_processor(&machine);
    return launch_words(entry, test, mode, layout, &machine, targets, resolve);
}

int rt_machine_word_launch(WordEntry entry, const char *test, unsigned mode, Launch layout,
                           uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_machine(&machine);
    return launch_words(entry, test, mode, layout, &machine, targets, resolve);
}

static uint64_t export_result(WordEntry entry, const int32_t *input, unsigned count,
                              const unsigned char *order, unsigned outcomes, Machine *machine,
                              uintptr_t *targets) {
    State state = {.limit = MAX_HEAP, .machine = machine,
                   .facilities = machine ? machine->facilities : 0, .targets = targets};
    uint64_t args[6] = {0}, result = 0;
    for (unsigned i = 0; i < count; ++i) args[i] = (uint64_t)(int64_t)input[i];
    int status = entry(&state, &result, args);
#ifdef QS_THREADS
    if (state.parallel) state.stop_parallel(&state);
#endif
    uint64_t answer = (uint32_t)result;
    if (outcomes) answer <<= 32;
    if (status == NONE) answer = outcomes == NONE ? 1 : 0x4000;
    if (status == PANIC) {
        answer = (uint64_t)state.line << 32 | 0xc000 | order[state.problem];
    }
    release_reason_payload(&state.reason);
    release_reason_payload(&state.secondary.reason);
    shutdown_heap(&state);
    return answer;
}

bool rt_export_owner(uintptr_t *slot) {
    uintptr_t current = (uintptr_t)__builtin_thread_pointer();
    uintptr_t owner = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!owner && current && __atomic_compare_exchange_n(slot, &owner, current, false,
                                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
    return owner && current == owner;
}

uint64_t rt_export(WordEntry entry, const int32_t *input, unsigned count,
                   const unsigned char *order, unsigned outcomes) {
    return export_result(entry, input, count, order, outcomes, NULL, NULL);
}

uint64_t rt_dispatch_export(WordEntry entry, const int32_t *input, unsigned count,
                            const unsigned char *order, unsigned outcomes, MachineSnapshot *snapshot,
                            CpuResolver resolve) {
    Machine machine;
    library_machine(&machine, snapshot, NULL, resolve);
    return export_result(entry, input, count, order, outcomes, &machine, snapshot->targets);
}

uint64_t rt_processor_export(WordEntry entry, const int32_t *input, unsigned count,
                             const unsigned char *order, unsigned outcomes, MachineSnapshot *snapshot,
                             CpuResolver resolve) {
    Machine machine;
    library_machine(&machine, snapshot, snapshot_processor, resolve);
    return export_result(entry, input, count, order, outcomes, &machine, snapshot->targets);
}

uint64_t rt_machine_export(WordEntry entry, const int32_t *input, unsigned count,
                           const unsigned char *order, unsigned outcomes, MachineSnapshot *snapshot,
                           CpuResolver resolve) {
    Machine machine;
    library_machine(&machine, snapshot, snapshot_machine, resolve);
    return export_result(entry, input, count, order, outcomes, &machine, snapshot->targets);
}
