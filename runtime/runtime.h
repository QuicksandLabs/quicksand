#ifndef QS_RUNTIME_H
#define QS_RUNTIME_H

#define QS_RUNTIME_PHYSICAL_TYPES 1

#include "numeric.h"
#include "heap_layout.h"
#include "row_layout.h"
#include "search.h"
#include "number_text.h"
#include "scalar_input.h"
#include "scalar_cell.h"
#include "task_layout.h"
#include "duty_layout.h"

typedef struct Allocation Allocation;
typedef struct Segment Segment;
typedef struct Page Page;
typedef struct Frame Frame;
typedef struct Region Region;
#include "work_budget.h"
typedef struct State State;
typedef struct Direct Direct;

struct Frame {
    Frame *parent;
    const Limits *limits;
    size_t stack_limit, previous_heap;
    Duty *duties;
    uint32_t entry_stack, depth_left;
};

enum {
    SEGMENT_SIZE = 4 << 20,
#ifdef QS_THREADS
    METADATA = 8192,
#else
    METADATA = 4096,
#endif
    PAGES = (SEGMENT_SIZE - METADATA) / PAGE_SIZE,
    SEGMENT_BYTES = METADATA + PAGES * PAGE_SIZE
};

typedef struct {
    uint64_t bits;
    Allocation *owner;
    int64_t length;
    int64_t stride;
} Value;

/* The remaining generic adapters reject obsolete strided text rather
 * than passing it to a contiguous native kernel. Empty values need no
 * address or stride. Native spans themselves have no stride field. */
static inline bool contiguous_text_value(Value text, unsigned width) {
    return text.length >= 0 && (!text.length || text.stride == (int64_t)width);
}

typedef struct {
    Allocation *allocation;
    size_t length;
} PackedList;

typedef struct {
    const unsigned char *data;
    size_t length;
} BorrowedSpan;

/* A split-row view of a compiler-known local owner needs no owner
 * pointer: only its first logical row and count cross runtime code. */
typedef struct {
    size_t first, length;
} RowWindow;


typedef struct {
    uintptr_t address;
    size_t length;
} TextBytes;

typedef struct {
    Allocation *allocation;
    size_t length;
} TextViewList;

_Static_assert(sizeof(TextViewList) == sizeof(PackedList), "typed text view list layout");

_Static_assert(sizeof(TextBytes) == 16 && offsetof(TextBytes, length) == 8, "borrowed byte text span layout");

_Static_assert(sizeof(BorrowedSpan) == 16 && offsetof(BorrowedSpan, length) == 8,
               "borrowed scalar span packet layout");

typedef struct {
    Allocation *allocation;
    uint32_t length, offset;
} PackedSlice;

_Static_assert(sizeof(PackedList) == 2 * sizeof(uintptr_t), "packed scalar list layout");
_Static_assert(sizeof(PackedSlice) == sizeof(PackedList) && offsetof(PackedSlice, length) == 8 &&
               offsetof(PackedSlice, offset) == 12, "compact contiguous scalar slice layout");


static inline bool borrowed_rows(Value v) {
    return !v.owner && v.stride > UINT32_MAX;
}

/* Stack row ranges need a logical first row and the existing marker.
 * All subsequent rows are contiguous in the logical row order. */
static inline int64_t row_cursor(int64_t first) {
    return (int64_t)(((uint64_t)first + 1) << 32);
}

static inline int64_t first_row(Value v) {
    return (int64_t)((uint64_t)v.stride >> 32) - 1;
}

/* Bare LIST denotes a single row list. Nested row lists retain their
 * list depth and contain ordinary managed cells, not logical row indices. */
static inline size_t contiguous_view_width(Type type) {
    return type == LIST ? 1 : element_bytes(element(type));
}

typedef struct NativeDiagnosticPlan NativeDiagnosticPlan;
enum { REASON_HEADER, REASON_SPAN, REASON_NATIVE };

typedef struct {
    unsigned char *primary, *secondary;
    size_t primary_bytes, secondary_bytes;
} NativeDiagnosticTarget;

_Static_assert(sizeof(NativeDiagnosticTarget) == 4 * WHOLE_SLOT_SIZE &&
               offsetof(NativeDiagnosticTarget, primary_bytes) == 2 * WHOLE_SLOT_SIZE, "native diagnostic target layout");

typedef struct {
    const unsigned char *address;
    Allocation *view_owner;
    uint32_t count_or_owned;
    uint8_t form;
} ReasonPayload;

_Static_assert(sizeof(ReasonPayload) == 3 * WHOLE_SLOT_SIZE, "native diagnostic layout");

typedef struct {
    unsigned tag, line, problem;
    bool more;
    ReasonPayload reason;
} Diagnostic;

typedef struct {
    Diagnostic primary, secondary;
} CleanupState;

typedef struct {
    const Allocation *source;
    const Value *principal;
    unsigned count;
    uint64_t grant;
    int32_t tenant;
    bool revoked;
} Request;

typedef int (*Entry)(State *, Value *, Value *);
typedef int (*WordEntry)(State *, uint64_t *, const uint64_t *);
typedef void (*TaskResultTransfer)(void *, uint64_t *);
typedef struct { WordEntry entry; TaskResultTransfer transfer; } ThreadResultEntry;
typedef struct {
    uintptr_t entry;
    const NativeDiagnosticPlan *plan;
    TaskResultTransfer transfer;
} NativeHeaderResultEntry;
_Static_assert(sizeof(NativeHeaderResultEntry)==3*WHOLE_SLOT_SIZE &&
               NATIVE_HEADER_ENTRY_BYTES%16==0 && NATIVE_HEADER_ENTRY_BYTES>=sizeof(NativeHeaderResultEntry),
               "native header result launch descriptor");

typedef union { Entry value; WordEntry word; const ThreadResultEntry *typed; } ThreadEntry;
_Static_assert(sizeof(ThreadResultEntry) == THREAD_RESULT_ENTRY_BYTES, "typed thread entry descriptor");
typedef int (*RawThreadJoin)(State *, void *, uint64_t *);
_Static_assert(sizeof(ThreadEntry) == sizeof(Entry), "thread entry register ABI");
typedef int (*TailEntry)(State *, Value *, Value *, Value *);
typedef int (*WordTailEntry)(State *, uint64_t *, const uint64_t *, uint64_t *);
typedef int (*NativeOutcomeTailEntry)(State *, uint64_t *, const uint64_t *, uint64_t *, unsigned char *, const NativeDiagnosticTarget *);

#ifdef QS_THREADS
typedef int (*ThreadSpawn)(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_start(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *)
    __attribute__((visibility("hidden")));
int rt_thread_start_words(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *)
    __attribute__((visibility("hidden")));
int rt_thread_join(State *, void *, uint64_t *) __attribute__((visibility("hidden")));
int rt_thread_join_words(State *, void *, uint64_t *) __attribute__((visibility("hidden")));
int rt_thread_start_typed(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_start_typed_words(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_start_span_words(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_start_taken_span_words(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_start_typed_span_words(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_thread_join_typed(State *, void *, uint64_t *);
int rt_thread_join_typed_words(State *, void *, uint64_t *);
int rt_thread_cleanup(State *, void *, void *) __attribute__((visibility("hidden")));
#endif

typedef struct PageCache {
    Page *pool, *available[CLASS_COUNT], *vacant[CLASS_COUNT][2];
    struct PageCache *next;
    unsigned policy;
    bool local_only;
} PageCache;

struct State {
    unsigned tag, line;
    unsigned problem, facilities;
    struct Machine *machine;
    uintptr_t *targets;
#ifdef QS_THREADS
    ThreadSpawn spawn;
    RawThreadJoin join;
#endif
    size_t stack, heap, limit, stack_limit;
    WorkBudget *budget;
    Frame *frame;
    Region *region;
    Value *authority;
    const Request *request;
    Segment *segments;
    PageCache pages, *placement;
    size_t mapped;
    uint64_t hash_source;
    ReasonPayload reason;
    Diagnostic secondary;
    unsigned cpu, begin, end;
    bool discard_input, local_direct;
    unsigned char *input;
    union {
        struct TaskScope *tasks;
        struct Simulation *simulation;
    };
#ifdef QS_THREADS
    State *root;
    struct ParallelPool *parallel;
    void (*stop_parallel)(State *);
    Page *owned, *ready[CLASS_COUNT];
    Direct *direct;
    Allocation *pending;
    size_t team_mapped, thread_bytes;
    unsigned pool_lock, input_lock, output_lock, parallelism;
    bool writing;
    unsigned work_lock;
    struct LimitShare *share;
#endif
    void (*finish_budget_tasks)(State *, WorkBudget *);
};

struct Region {
    size_t used, limit;
    Allocation *(*take)(State *, size_t);
    void (*drop)(Region *, Allocation *);
};

static inline size_t *heap_limit(State *s) {
    return s->region ? &s->region->limit : &s->limit;
}

#ifdef QS_INLINE_HEAP_QUERY
__attribute__((always_inline))
#endif
static inline size_t available_heap(State *s) {
    size_t used = s->region ? s->region->used : s->heap;
    size_t limit = *heap_limit(s);
    return used < limit ? limit - used : 0;
}

#ifdef QS_THREADS
size_t shared_heap(State *s);
#endif

static inline size_t growth_room(State *s) {
#ifdef QS_THREADS
    if (s->share && !s->region) return shared_heap(s);
#endif
    return available_heap(s);
}

struct Allocation {
    uint32_t references, extent;
    unsigned char data[];
};

_Static_assert(sizeof(Value) == SLOT_SIZE && sizeof(Frame) == FRAME_HEADER, "frame layout");
_Static_assert(offsetof(Frame, duties) == FRAME_DUTIES, "cleanup chain offset");
_Static_assert(offsetof(State, line) == 4 && offsetof(State, problem) == 8, "outcome layout");
_Static_assert(offsetof(Value, length) == 16, "dynamic table offset");
_Static_assert(sizeof(Allocation) == ALLOCATION_HEADER, "allocation metadata size");

#define MANAGED_LIST UINT32_C(0x80000000)

_Static_assert(MAX_HEAP <= ALLOCATION_PAYLOAD && MAX_STACK <= ALLOCATION_PAYLOAD, "allocation flags");

static inline Region *allocation_region(const Allocation *p) {
    if (!(p->extent & SCOPED_ALLOCATION)) return NULL;
    Region *region;
    __builtin_memcpy(&region, (const unsigned char *)(const void *)p - sizeof(region), sizeof(region));
    return region;
}

static inline size_t payload_bytes(const Allocation *p) {
    return p->extent & ALLOCATION_PAYLOAD;
}

static inline bool direct_block(const Allocation *p) {
    return !(p->extent & (SCOPED_ALLOCATION | STACK_ALLOCATION)) &&
           payload_bytes(p) > DIRECT_THRESHOLD - sizeof(Allocation);
}

static inline size_t allocated_bytes(const Allocation *p) {
    if (p->extent & STACK_ALLOCATION) return 0;
    if (p->extent & SCOPED_ALLOCATION) return payload_bytes(p) + ALLOCATION_ALIGNMENT;
    return payload_bytes(p) + sizeof(Allocation) + (direct_block(p) ? DIRECT_PREFIX : 0);
}

static inline size_t managed_count(const Allocation *p) {
    uint32_t result;
    __builtin_memcpy(&result, p->data, sizeof(result));
    return result;
}

static inline void set_managed_count(Allocation *p, size_t count) {
    _Static_assert(MAX_LENGTH <= UINT32_MAX && MAX_HEAP <= UINT32_MAX, "managed count");
    uint32_t length = (uint32_t)count;
    __builtin_memcpy(p->data, &length, sizeof(length));
}

static inline uint32_t stored_capacity(const Allocation *p) {
    uint32_t capacity;
    __builtin_memcpy(&capacity, p->data + ROW_CAPACITY_OFFSET, sizeof(capacity));
    return capacity;
}

static inline void set_stored_capacity(Allocation *p, size_t count) {
    uint32_t capacity = (uint32_t)count;
    __builtin_memcpy(p->data + ROW_CAPACITY_OFFSET, &capacity, sizeof(capacity));
}

static inline const RowLayout *managed_layout(const Allocation *p) {
    const RowLayout *layout;
    __builtin_memcpy(&layout, p->data + sizeof(size_t), sizeof(layout));
    return layout;
}

static inline void set_managed_layout(Allocation *p, const RowLayout *layout) {
    _Static_assert(MANAGED_PREFIX >= sizeof(size_t) + sizeof(layout), "managed collection layout");
    __builtin_memcpy(p->data + sizeof(size_t), &layout, sizeof(layout));
}

static inline unsigned char *packed_data(const PackedList *list) {
    return list->allocation ? list->allocation->data : NULL;
}

static inline unsigned char *data(Value v) {
    return (unsigned char *)(uintptr_t)v.bits;
}

static inline Allocation *whole_text_owner(const unsigned char *header) {
    return header ? (Allocation *)(uintptr_t)((uintptr_t)header - offsetof(Allocation, data)) : NULL;
}

static inline size_t whole_text_length(const unsigned char *header) {
    size_t length = 0;
    if (header) __builtin_memcpy(&length, header, TEXT_PREFIX);
    return length;
}

static inline unsigned char *whole_text_chars(unsigned char *header) {
    return header ? header + TEXT_PREFIX : NULL;
}


static inline void terminate_units(Value v, size_t width) {
    __builtin_memcpy(data(v) - TEXT_PREFIX, &v.length, TEXT_PREFIX);
    unsigned char *end = data(v) + (size_t)v.length * width;
    if (width == 2) store_unit16(end, 0);
    else *end = 0;
}

static inline void terminate_text(Value v) {
    terminate_units(v, 1);
}

static inline Value number(uint64_t bits) {
    return (Value){.bits = bits};
}

static inline Value bytes(const void *p, int64_t len) {
    return (Value){.bits = (uintptr_t)p, .length = len, .stride = 1};
}

static inline Value *item(Value v, int64_t i) {
    return (Value *)(void *)data(v)+i;
}

static inline unsigned char unit(Value v, int64_t i) {
    return data(v)[i];
}

#ifdef QS_THREADS
#define SHARED_REFERENCES UINT32_C(0x80000000)
#endif

static inline uint32_t reference_count(const Allocation *p) {
#ifdef QS_THREADS
    return __atomic_load_n(&p->references, __ATOMIC_RELAXED);
#else
    return p->references;
#endif
}

static inline bool exclusive_owner(const Allocation *p) {
    return reference_count(p) == 1;
}

static inline __attribute__((always_inline)) void retain_reference(Allocation *p) {
    if (!p) return;
    uint32_t count = reference_count(p);
#ifdef QS_THREADS
    if (count & SHARED_REFERENCES) {
        __atomic_fetch_add(&p->references, 1, __ATOMIC_RELAXED);
        return;
    }
#endif
    p->references = count + 1;
}

static inline Value retain(Value v) {
    retain_reference(v.owner);
    return v;
}

static inline bool drop_reference(Allocation *p) {
    uint32_t count = reference_count(p);
#ifdef QS_THREADS
    if (count & SHARED_REFERENCES)
        return __atomic_fetch_sub(&p->references, 1, __ATOMIC_ACQ_REL) == (SHARED_REFERENCES | 1);
#endif
    p->references = count - 1;
    return count == 1;
}

static inline __attribute__((always_inline)) void move_bytes(void *dest, const void *src, size_t n) {
    if (!n) return;
#if __STDC_HOSTED__
    __builtin_memmove(dest, src, n);
#else
    if (__builtin_constant_p(n) && n <= 32) __builtin_memcpy(dest, src, n);
    else __asm__ volatile("rep movsb" : "+D"(dest), "+S"(src), "+c"(n) : : "memory");
#endif
}

static inline Value load_cell(const unsigned char *p, Type type) {
    Type scalar_type = unqualified(type) & ~WRAP;
    if (scalar_type >= BOOL && scalar_type <= F64)
        return number(scalar_cell_bits(p, scalar_type));
    return *(const Value *)(const void *)p;
}

static inline Value list_value(Value v, int64_t i, Type type) {
    return load_cell(data(v)+(size_t)i*element_bytes(type),type);
}

static inline void store_cell(unsigned char *p, Value value, Type type) {
    switch (unqualified(type) & ~WRAP) {
    case BOOL: case I8: case U8: *p = (unsigned char)value.bits; break;
    case I16: case U16: __builtin_memcpy(p, &value.bits, 2); break;
    case I32: case U32: __builtin_memcpy(p, &value.bits, 4); break;
    case I64: case U64: case F64: __builtin_memcpy(p, &value.bits, 8); break;
    case F32: {
        float n = (float)real_bits(value.bits);
        __builtin_memcpy(p, &n, sizeof(n));
        break;
    }
    default:
        value = retain(value);
        __builtin_memcpy(p, &value, sizeof(value));
        break;
    }
}

static inline void store_element(Value *dst, int64_t i, Value value, Type type) {
    store_cell(data(*dst)+(size_t)i*element_bytes(type),value,type);
}

static inline Value literal(const char *message) {
    size_t len = 0;
    while (message[len]) ++len;
    return bytes(message, (int64_t)len);
}

static inline bool custom_reason(unsigned problem) {
    return problem == E_CUSTOM || problem == P_CUSTOM;
}

Value rt_reason_view(unsigned problem, const ReasonPayload *payload);
Value rt_reason_view_native_checked(unsigned problem, const ReasonPayload *payload);
void rt_report_reason_native_checked(unsigned status, unsigned line, unsigned problem, const ReasonPayload *payload);
#define reason_view rt_reason_view

unsigned quota_bound(const char *quota, const char *period, unsigned limit);
long linux_call(long id, long a, long b, long c, long d, long e, long f);
Allocation *acquire_unique(State *s, size_t size);
Allocation *acquire(State *s, size_t size);
Allocation *grow_direct(State *s, Allocation *p, size_t size);
Allocation *grow_unique_direct(State *s, Allocation *p, size_t size);
size_t block_bytes(size_t size);
void reclaim(Allocation *p);
void shutdown_heap(State *s);
typedef struct {
    uint64_t bits;
    unsigned status;
} ScalarCallResult;

_Static_assert(sizeof(ScalarCallResult) == 16 && offsetof(ScalarCallResult, status) == 8, "scalar call status registers");

int rt_stack_probe(State *s, size_t size);
ScalarCallResult rt_stack_probe_scalar(State *s, size_t size);
int rt_scheduler_open(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close(State *s, Duty *node);
int rt_scheduler_open_words(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_words(State *s, Duty *node);
int rt_task_spawn_managed_raw(State *, uint64_t *, Value *, Entry, unsigned);
int rt_task_spawn_mixed_raw(State *, uint64_t *, Value *, Entry, unsigned);
int rt_task_spawn_values_mixed_raw(State *, uint64_t *, Value *, Entry, unsigned);
int rt_task_await_managed_raw(State *, Value *, uint64_t *);
int rt_task_await_mixed_raw(State *, Value *, uint64_t *);
int rt_task_await_values_mixed_raw(State *, Value *, uint64_t *);
typedef struct { uint64_t bits; unsigned status; } TaskWord;
_Static_assert(sizeof(TaskWord) == 16 && offsetof(TaskWord, status) == 8, "scalar task result registers");
#ifndef QS_TASK_TYPED_DROPS
int rt_task_spawn_word_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
#endif
TaskWord rt_task_await_word_raw(State *s, uint64_t *handle);
int rt_scheduler_open_words_only(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_words_only(State *s, Duty *node);
int rt_task_spawn_words_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
TaskWord rt_task_await_words_raw(State *s, uint64_t *handle);
int rt_scheduler_open_codes_only(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_codes_only(State *s, Duty *node);
int rt_task_spawn_codes_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
TaskWord rt_task_await_codes_raw(State *s, uint64_t *handle);
int rt_scheduler_open_headers_only(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_headers_only(State *s, Duty *node);
int rt_task_spawn_headers_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
TaskWord rt_task_await_headers_raw(State *s, uint64_t *handle);
int rt_scheduler_open_values_mixed(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_values_mixed(State *s, Duty *node);
int rt_task_spawn_values_word_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
TaskWord rt_task_await_values_word_raw(State *s, uint64_t *handle);
int rt_scheduler_open_values_only(State *s, Duty *node, uint64_t count, unsigned stack);
int rt_scheduler_close_values_only(State *s, Duty *node);
int rt_task_spawn_values_raw(State *s, uint64_t *handle, const uint64_t *args, WordEntry entry, unsigned layout);
TaskWord rt_task_await_values_raw(State *s, uint64_t *handle);
int rt_task_await_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_task_await_values_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_scheduler_open_product_words(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_product_words(State *, Duty *);
int rt_task_spawn_product_words_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned);
TaskWord rt_task_await_product_word_raw(State *, uint64_t *);
int rt_task_await_product_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_scheduler_open_product_headers(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_product_headers(State *, Duty *);
int rt_task_spawn_product_headers_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned);
TaskWord rt_task_await_product_headers_word_raw(State *, uint64_t *);
int rt_task_await_product_headers_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_scheduler_open_product_codes(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_product_codes(State *, Duty *);
int rt_task_spawn_product_codes_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned);
TaskWord rt_task_await_product_codes_word_raw(State *, uint64_t *);
int rt_task_await_product_codes_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_scheduler_open_owned_text(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_owned_text(State *, Duty *);
int rt_task_spawn_owned_text_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned);
int rt_task_await_unique_text_raw(State *, unsigned char **, uint64_t *);
void rt_task_transfer_unique_text(void *, uint64_t *) __attribute__((visibility("hidden")));
void rt_thread_transfer_unique_list(void *, uint64_t *) __attribute__((visibility("hidden")));
void rt_transfer_owned_header_result(void *,uint64_t *);
void rt_transfer_header_result_pattern(void *,uint64_t *,unsigned);
#define QS_HEADER_RESULT_DECLARE(N) void rt_transfer_header_result_except_##N(void *,uint64_t *);
#include "native_header_result_indices.h"
QS_NATIVE_HEADER_RESULT_INDICES(QS_HEADER_RESULT_DECLARE)
#undef QS_HEADER_RESULT_DECLARE

int rt_scheduler_open_typed_drops(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_typed_drops(State *, Duty *);
int rt_scheduler_open_native_outcomes(State *, Duty *, uint64_t, unsigned, unsigned char *, unsigned);
int rt_scheduler_close_native_outcomes(State *, Duty *);
int rt_task_spawn_native_word_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, TaskResultTransfer);
TaskWord rt_task_await_native_word_raw(State *, uint64_t *);
int rt_task_await_native_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_task_await_native_unique_text_raw(State *, unsigned char **, uint64_t *);
uint64_t rt_native_outcome_extract(State *, unsigned char *, unsigned);
int rt_native_outcome_publish(State *, const NativeDiagnosticPlan *, unsigned, const unsigned char *, unsigned char *);
unsigned rt_native_outcome_variant(const State *);
int rt_native_diagnostics_transfer(State *, const NativeDiagnosticTarget *);
void rt_native_outcome_take_text(State *, unsigned char **, unsigned);
void rt_native_outcome_take_list(State *, PackedList *, unsigned);
void rt_native_outcome_take_header_rows(State *, PackedList *, unsigned, const RowLayout *);
void rt_native_outcome_take_nested_list(State *, PackedList *, unsigned);
void rt_native_outcome_take_header_list(State *, PackedList *, unsigned);
void rt_native_outcome_take_header_list_except(State *, PackedList *, unsigned, unsigned);
int rt_task_spawn_native_owned_text_outcome_raw(State *, uint64_t *, const uint64_t *, uintptr_t, unsigned, const NativeDiagnosticPlan *);
int rt_task_spawn_native_owned_list_outcome_raw(State *, uint64_t *, const uint64_t *, uintptr_t, unsigned, const NativeDiagnosticPlan *);
int rt_task_spawn_native_header_outcome_raw(State *,uint64_t *,const uint64_t *,const NativeHeaderResultEntry *,unsigned);
int rt_task_spawn_native_outcome_raw(State *, uint64_t *, const uint64_t *, uintptr_t, unsigned, const NativeDiagnosticPlan *);
int rt_task_await_native_outcome_raw(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *, unsigned);
int rt_task_spawn_typed_mixed_raw(State *, uint64_t *, Value *, Entry, unsigned);
int rt_task_spawn_typed_word_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, TaskResultTransfer);
int rt_task_await_typed_mixed_raw(State *, Value *, uint64_t *);
TaskWord rt_task_await_typed_word_raw(State *, uint64_t *);
int rt_task_await_typed_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_task_await_typed_unique_text_raw(State *, unsigned char **, uint64_t *);
int rt_scheduler_open_word_typed_drops(State *, Duty *, uint64_t, unsigned);
int rt_scheduler_close_word_typed_drops(State *, Duty *);
int rt_task_spawn_word_typed_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, TaskResultTransfer);
TaskWord rt_task_await_word_typed_raw(State *, uint64_t *);
int rt_task_await_word_typed_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_task_await_word_typed_unique_text_raw(State *, unsigned char **, uint64_t *);

#ifdef QS_THREADS
int rt_thread_parallel(State *s, Value *dst, Value *args, Entry fn, uint64_t layout, uint64_t plan);
int rt_thread_parallel_words(State *s, uint64_t *dst, const uint64_t *args, WordEntry fn, uint64_t layout, uint64_t plan);
int rt_thread_parallel_output_words(State *s, uint64_t *dst, const uint64_t *args, WordEntry fn, uint64_t layout, uint64_t plan);
bool publish_value(Value value);
void *worker_map(State *s, size_t bytes);
void worker_unmap(State *s, void *ptr, size_t bytes);
bool publish_rows(Allocation *p, const RowLayout *layout);
void stream_lock(unsigned *word);
void stream_unlock(unsigned *word);
void start_output(State *s);
int print_result(State *s, bool ok);
void drain_heap(State *s);
bool adopt_heap(State *dst, State *src);
typedef struct ShareLink ShareLink;
struct ShareLink {
    ShareLink *prev, *next;
    void (*finish)(State *, ShareLink *);
};
typedef struct LimitShare {
    unsigned lock;
    size_t left, drawn, cap;
    struct LimitShare *outer;
    State *owner;
    Frame *frame;
    ShareLink *tasks;
} LimitShare;
LimitShare *share_open(State *s, Frame *frame);
bool share_child(State *s, size_t cap);
bool share_refill(State *s, size_t size);
size_t shared_heap(State *s);
void share_return(State *s);
void share_excess(State *s);
void share_leave(State *s);
bool share_adopt(State *dst, State *src);
void share_link(LimitShare *share, ShareLink *link, void (*finish)(State *, ShareLink *));
void share_unlink(LimitShare *share, ShareLink *link);
static inline State *heap_root(State *s) {
    return s->root ? s->root : s;
}
#endif
uint64_t rt_available_native(State *s);
uint64_t rt_cpu_here_native(State *s, unsigned field);
ScalarNumber rt_random_native(State *s);
ScalarNumber rt_time_native(State *s, uint64_t input, unsigned kind);
void release(Value v);
void release_rows(Allocation *p, const RowLayout *layout);
void rt_release_reason_payload(const ReasonPayload *reason);
void rt_release_reason_owned_native(const ReasonPayload *reason);
void rt_release_reason_native_only(const ReasonPayload *reason);
void rt_release_reason_owned_list_native(const ReasonPayload *reason);
void rt_release_reason_list_native_only(const ReasonPayload *reason);
void rt_release_reason_owned_nested_native(const ReasonPayload *reason);
void rt_release_reason_nested_native_only(const ReasonPayload *reason);
void release_unique_nested_list(PackedList list);
void release_unique_header_list(PackedList list);
int rt_format_unique_header_list(State *,unsigned char **,const PackedList *);
int rt_format_unique_header_list16(State *,unsigned char **,const PackedList *);
void release_header_list_except(PackedList list, unsigned literal);
void rt_drop_header_list_except(PackedList *, unsigned);
void rt_move_header_list_except(PackedList *, PackedList *, unsigned);
int rt_new_header_list_except(State *, PackedList *, unsigned, unsigned);
void rt_release_reason_owned_header_native(const ReasonPayload *reason);
void rt_release_reason_header_native_only(const ReasonPayload *reason);
void rt_release_reason_owned_nested_header_native(const ReasonPayload *reason);
void rt_release_reason_nested_header_native_only(const ReasonPayload *reason);
void rt_release_reason_pattern_header_native_only(const ReasonPayload *);
void rt_release_reason_owned_pattern_header_native(const ReasonPayload *);
void rt_release_reason_nested_pattern_header_native_only(const ReasonPayload *);
void rt_release_reason_owned_nested_pattern_header_native(const ReasonPayload *);
void rt_release_reason_header_rows_native_only(const ReasonPayload *);
void rt_release_reason_nested_header_rows_native_only(const ReasonPayload *);
void rt_release_reason_owned_nested_header_rows_native(const ReasonPayload *);
void rt_release_reason_recursive_rows_native_only(const ReasonPayload *);
void rt_release_reason_owned_recursive_rows_native(const ReasonPayload *);
void rt_release_reason_recursive_collection_rows_native_only(const ReasonPayload *);
void rt_release_reason_owned_recursive_collection_rows_native(const ReasonPayload *);

void rt_release_reason_owned_header_rows_native(const ReasonPayload *);
#define release_reason_payload rt_release_reason_payload
static inline void replace_reason_payload(ReasonPayload *slot, ReasonPayload reason) {
    release_reason_payload(slot);
    *slot = reason;
}
void replace(Value *slot, Value v);
int rt_fail_code(State *s, Reason problem);
int rt_fail_code_only(State *s, Reason problem);
Value rt_reason_view_code(unsigned problem, const ReasonPayload *payload);
Value rt_reason_view_header(unsigned problem, const ReasonPayload *payload);
void rt_release_reason_code(const ReasonPayload *reason);
void rt_release_reason_header(const ReasonPayload *reason);
int rt_fail_static_header(State *s, const unsigned char *header, Reason problem);
int rt_fail_owned_header(State *s, const unsigned char *header, Reason problem);
int rt_fail_move_header(State *s, unsigned char **slot, Reason problem);
ScalarCallResult rt_fail_code_scalar(State *s, Reason problem);
void rt_catch_discard(State *s);
void rt_catch_code_span(State *s, BorrowedSpan *dst);
void rt_catch_static_header_span(State *s, BorrowedSpan *dst);
void rt_catch_native_header_span(State *s, BorrowedSpan *dst);
void rt_catch_native_static_header(State *s, const unsigned char **dst);

static inline __attribute__((always_inline)) int failure(State *s, Reason problem) {
    return rt_fail_code(s, problem);
}
void rt_enter(Value *frame, Value *args, size_t count, size_t slots);
void rt_take_arguments(Value *frame, Value *args, size_t count, size_t slots);
void rt_tail_enter(Value *frame, Value *args, size_t count, size_t slots, Value *exchange);
int rt_tail_depth(State *s);
int rt_leave_plain(State *s, Value *frame, size_t slots);
int rt_leave_empty(State *s);
int rt_leave_owned(State *s, unsigned char **owned, size_t whole);
int rt_leave_unique_owned(State *s, const void *owned, size_t whole);
int rt_leave_whole_plain(State *s, Value *frame, size_t slots, size_t whole);
int rt_leave_whole(State *s, Value *frame, size_t slots, size_t whole);
int rt_leave_packed_plain(State *s, Value *frame, size_t slots, size_t whole, size_t packed);
int rt_leave_packed(State *s, Value *frame, size_t slots, size_t whole, size_t packed);
int rt_leave_packed_only(State *s, unsigned char **frame, size_t whole, size_t packed);
int rt_leave_view_lists(State *s, Value *frame, size_t slots, size_t whole, size_t packed, size_t views);
int rt_leave_view_lists_plain(State *s, Value *frame, size_t slots, size_t views);
int rt_leave_view_lists_whole(State *s, Value *frame, size_t slots, size_t whole, size_t views);
int rt_tail_begin(State *s, Value *dst, Value *args, TailEntry fn, unsigned slots);
int rt_word_tail_begin(State *s, uint64_t *dst, const uint64_t *args, WordTailEntry fn, unsigned slots);
int rt_native_outcome_tail_begin(State *, uint64_t *, const uint64_t *, NativeOutcomeTailEntry, unsigned char *, const NativeDiagnosticTarget *, unsigned);
int rt_native_text_outcome_tail_begin(State *, uint64_t *, const uint64_t *, NativeOutcomeTailEntry, unsigned char *, const NativeDiagnosticTarget *, unsigned);
int rt_native_collection_outcome_tail_begin(State *,uint64_t *,const uint64_t *,NativeOutcomeTailEntry,unsigned char *,const NativeDiagnosticTarget *,unsigned);
int rt_word_tail_leave(State *s, Value *frame, size_t slots);
int rt_tail_leave(State *s, Value *frame, size_t slots, Value *exchange, Value *args, unsigned count);
void begin_cleanup(State *s, CleanupState *saved);
void end_cleanup(State *s, CleanupState *saved, int status);
void cleanup_entry(State *s, CleanupEntry run, void *payload);
void rt_track(State *s, Duty *node, void *payload, CleanupEntry cleanup);
void rt_unwind(State *s, Duty *checkpoint);
void rt_consume(State *s, Duty *node);
int rt_enter_region(State *s, Duty *node, uint64_t capacity, unsigned kind);
int rt_enter_fuel(State *s, Duty *node, uint64_t *credit, WorkBudget *scope);
void rt_exit_scope(State *s, Duty *node);
int rt_charge_work(State *s);
int rt_authority(State *s, Duty *node, Value *handle, Value *meta);
int rt_db_new(State *s, Value *dst);
int rt_db_begin(State *s, Value *dst, Value *source);
int rt_db_commit(State *s, Value *unused, Value *tx);
void rt_db_only(State *s, Value *dst, Value *source);
int rt_db_restrict(State *s, Value *dst, Value *source, Entry condition, unsigned stack);
int rt_db_protect(State *s, Value *dst, Value *source, Entry rule, unsigned layout, unsigned stack);
void rt_db_cap(State *s, Value *dst, Value *source, Value *key);
int rt_db_open(State *s, Value *dst, Value *handle, Value *unused, unsigned count);
int rt_db_read(State *s, Value *dst, Value *receiver, Value *key, unsigned count);
int rt_db_write(State *s, Value *key, Value *receiver, Value *values, unsigned count);
int allocate_value(State *s, Value *dst, size_t length, Type type);
void release_packed(PackedList list);
void release_unique_packed(PackedList list);
void rt_drop_unique_packed(PackedList *list);
void rt_move_unique_packed(PackedList *dst, PackedList *src);
void rt_release_unique_packed_frame(const void *slots, size_t count);
int rt_new_slice(State *s, PackedSlice *dst, unsigned info);
typedef int BorrowedSubview(State *, BorrowedSpan *, const BorrowedSpan *, const int64_t *, unsigned);
BorrowedSubview rt_view_borrowed_contiguous8, rt_view_borrowed_contiguous16,
                rt_view_borrowed_contiguous32, rt_view_borrowed_contiguous64;
int rt_view_borrowed_words(State *, BorrowedSpan *, const unsigned char *, size_t, const int64_t *, unsigned);
#define DECLARE_PACKED_SEARCH(name) \
int64_t rt_index_packed_##name(State *, const unsigned char *, size_t, uint64_t); \
uint64_t rt_count_packed_##name(State *, const unsigned char *, size_t, uint64_t);
DECLARE_PACKED_SEARCH(bool)
DECLARE_PACKED_SEARCH(i8)
DECLARE_PACKED_SEARCH(u8)
DECLARE_PACKED_SEARCH(i16)
DECLARE_PACKED_SEARCH(u16)
DECLARE_PACKED_SEARCH(i32)
DECLARE_PACKED_SEARCH(u32)
DECLARE_PACKED_SEARCH(i64)
DECLARE_PACKED_SEARCH(u64)
DECLARE_PACKED_SEARCH(f32)
DECLARE_PACKED_SEARCH(f64)
#undef DECLARE_PACKED_SEARCH

#define DECLARE_PACKED_EXTREME(name) \
ScalarNumber rt_extreme_packed_##name(State *, const unsigned char *, size_t, bool);
DECLARE_PACKED_EXTREME(i8)
DECLARE_PACKED_EXTREME(u8)
DECLARE_PACKED_EXTREME(i16)
DECLARE_PACKED_EXTREME(u16)
DECLARE_PACKED_EXTREME(i32)
DECLARE_PACKED_EXTREME(u32)
DECLARE_PACKED_EXTREME(i64)
DECLARE_PACKED_EXTREME(u64)
DECLARE_PACKED_EXTREME(f32)
DECLARE_PACKED_EXTREME(f64)
#undef DECLARE_PACKED_EXTREME
#define DECLARE_PACKED_MUTATIONS(name, Home) \
int rt_insert_##name(State *, Home *, uint64_t, uint64_t, unsigned); \
ScalarNumber rt_remove_##name(State *, Home *, uint64_t, unsigned); \
int rt_reverse_##name(State *, Home *, Type);
DECLARE_PACKED_MUTATIONS(packed, PackedList)
DECLARE_PACKED_MUTATIONS(slice, PackedSlice)
DECLARE_PACKED_MUTATIONS(unique_packed, PackedList)
#undef DECLARE_PACKED_MUTATIONS
ScalarNumber rt_pop_packed(State *, PackedList *, Type);
ScalarNumber rt_pop_slice(State *, PackedSlice *, Type);
#define DECLARE_PACKED_EXTRA(name, Home) \
int rt_extend_##name##_list(State *, Home *, const PackedList *, Type); \
int rt_extend_##name##_view(State *, Home *, const void *, Type);
DECLARE_PACKED_EXTRA(packed, PackedList)
DECLARE_PACKED_EXTRA(slice, PackedSlice)
int rt_extend_unique_packed_list(State *, PackedList *, const PackedList *, Type);
int rt_extend_unique_packed_span(State *, PackedList *, const unsigned char *, size_t, Type);
#undef DECLARE_PACKED_EXTRA
void sort_cells8(State *, unsigned char *, size_t, Type);
void rt_sort_scalar_span8(State *, unsigned char *, size_t, Type);
int rt_sort_packed8(State *, PackedList *, Type);
int rt_sort_slice8(State *, PackedSlice *, Type);
int rt_sort_unique_packed8(State *, PackedList *, Type);
void sort_cells16(State *, unsigned char *, size_t, Type);
void rt_sort_scalar_span16(State *, unsigned char *, size_t, Type);
int rt_sort_packed16(State *, PackedList *, Type);
int rt_sort_slice16(State *, PackedSlice *, Type);
int rt_sort_unique_packed16(State *, PackedList *, Type);
void sort_cells32(State *, unsigned char *, size_t, Type);
void rt_sort_scalar_span32(State *, unsigned char *, size_t, Type);
int rt_sort_packed32(State *, PackedList *, Type);
int rt_sort_slice32(State *, PackedSlice *, Type);
int rt_sort_unique_packed32(State *, PackedList *, Type);
void sort_cells64(State *, unsigned char *, size_t, Type);
void rt_sort_scalar_span64(State *, unsigned char *, size_t, Type);
int rt_sort_packed64(State *, PackedList *, Type);
int rt_sort_slice64(State *, PackedSlice *, Type);
int rt_sort_unique_packed64(State *, PackedList *, Type);


#define DECLARE_PACKED_COMPARE(name) \
uint64_t rt_compare_pp_##name(State *, const PackedList *, const PackedList *, unsigned); \
uint64_t rt_compare_pv_##name(State *, const PackedList *, const void *, unsigned); \
uint64_t rt_compare_vp_##name(State *, const void *, const PackedList *, unsigned); \
uint64_t rt_compare_vv_##name(State *, const void *, const void *, unsigned);
DECLARE_PACKED_COMPARE(bool)
DECLARE_PACKED_COMPARE(i8)
DECLARE_PACKED_COMPARE(u8)
DECLARE_PACKED_COMPARE(i16)
DECLARE_PACKED_COMPARE(u16)
DECLARE_PACKED_COMPARE(i32)
DECLARE_PACKED_COMPARE(u32)
DECLARE_PACKED_COMPARE(i64)
DECLARE_PACKED_COMPARE(u64)
DECLARE_PACKED_COMPARE(f32)
DECLARE_PACKED_COMPARE(f64)
#undef DECLARE_PACKED_COMPARE
#define DECLARE_SPAN_COMPARE(name) \
uint64_t rt_compare_cc_##name(const unsigned char *, size_t, const unsigned char *, size_t, unsigned);
DECLARE_SPAN_COMPARE(bool)
DECLARE_SPAN_COMPARE(i8)
DECLARE_SPAN_COMPARE(u8)
DECLARE_SPAN_COMPARE(i16)
DECLARE_SPAN_COMPARE(u16)
DECLARE_SPAN_COMPARE(i32)
DECLARE_SPAN_COMPARE(u32)
DECLARE_SPAN_COMPARE(i64)
DECLARE_SPAN_COMPARE(u64)
DECLARE_SPAN_COMPARE(f32)
DECLARE_SPAN_COMPARE(f64)
#undef DECLARE_SPAN_COMPARE

void release_packed_frame(const void *slots, size_t count);
void release_view_list(TextViewList list);
void release_view_list_frame(const void *slots, size_t count);
void rt_drop_view_list(TextViewList *list);
void rt_copy_view_list(TextViewList *dst, const TextViewList *src);
void rt_move_view_list(TextViewList *dst, TextViewList *src);
int rt_split_view_list(State *s, TextViewList *dst, Value *text, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_target(State *s, TextViewList *dst, Value *text, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_auto(State *s, TextViewList *dst, Value *text, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list16(State *s, TextViewList *dst, Value *text, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_view_list(State *s, TextViewList *dst, Value *text);
int rt_lines_view_list8(State *s, TextViewList *dst, Value *text);
int rt_lines_view_list16(State *s, TextViewList *dst, Value *text);
int rt_split_unique_view_list_header(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_header_target(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_header_auto(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_header16(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_unique_view_list_header(State *s, PackedList *dst, const unsigned char *header);
int rt_lines_unique_view_list_header8(State *s, PackedList *dst, const unsigned char *header);
int rt_lines_unique_view_list_header16(State *s, PackedList *dst, const unsigned char *header);
int rt_split_borrowed_view_list_header(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_header_target(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_header_auto(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_header16(State *s, PackedList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_borrowed_view_list_header(State *s, PackedList *dst, const unsigned char *header);
int rt_lines_borrowed_view_list_header8(State *s, PackedList *dst, const unsigned char *header);
int rt_lines_borrowed_view_list_header16(State *s, PackedList *dst, const unsigned char *header);
int rt_get_borrowed_view_span(State *s, TextBytes *dst, const PackedList *list, uint64_t index, unsigned flags);
int rt_join_borrowed_view_list_header(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_unique_borrowed_view_list_header(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_borrowed_view_list_header16(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_unique_borrowed_view_list_header16(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
/* Split/lines from statically proven borrowed pointer/count storage. */
int rt_split_view_list_span_borrowed(State *s, TextViewList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_span_borrowed_target(State *s, TextViewList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_span_borrowed_auto(State *s, TextViewList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_span_borrowed16(State *s, TextViewList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_view_list_span_borrowed(State *s, TextViewList *dst, const TextBytes *source);
int rt_lines_view_list_span_borrowed8(State *s, TextViewList *dst, const TextBytes *source);
int rt_lines_view_list_span_borrowed16(State *s, TextViewList *dst, const TextBytes *source);
int rt_split_borrowed_view_list_span(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_span_target(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_span_auto(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_borrowed_view_list_span16(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_borrowed_view_list_span(State *s, PackedList *dst, const TextBytes *source);
int rt_lines_borrowed_view_list_span8(State *s, PackedList *dst, const TextBytes *source);
int rt_lines_borrowed_view_list_span16(State *s, PackedList *dst, const TextBytes *source);
int rt_split_unique_view_list_span(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_span_target(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_span_auto(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_unique_view_list_span16(State *s, PackedList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_unique_view_list_span(State *s, PackedList *dst, const TextBytes *source);
int rt_lines_unique_view_list_span8(State *s, PackedList *dst, const TextBytes *source);
int rt_lines_unique_view_list_span16(State *s, PackedList *dst, const TextBytes *source);
int rt_split_view_list_header_owned(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header_owned_target(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header_owned_auto(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header16_owned(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header_static(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header_static_target(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header_static_auto(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_split_view_list_header16_static(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit);
int rt_lines_view_list_header_owned(State *s, TextViewList *dst, const unsigned char *header);
int rt_lines_view_list_header8_owned(State *s, TextViewList *dst, const unsigned char *header);
int rt_lines_view_list_header16_owned(State *s, TextViewList *dst, const unsigned char *header);
int rt_lines_view_list_header_static(State *s, TextViewList *dst, const unsigned char *header);
int rt_lines_view_list_header8_static(State *s, TextViewList *dst, const unsigned char *header);
int rt_lines_view_list_header16_static(State *s, TextViewList *dst, const unsigned char *header);
int rt_get_view_list(State *s, Value *dst, const TextViewList *list, uint64_t index, unsigned flags);
int rt_get_view_span(State *s, TextBytes *dst, const TextViewList *list, uint64_t index, unsigned flags);
int rt_join_view_list(State *s, Value *dst, const TextViewList *list, const unsigned char *separator, size_t length);
int rt_join_view_list16(State *s, Value *dst, const TextViewList *list, const unsigned char *separator, size_t length);
int rt_join_view_list_header(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length);
int rt_join_unique_view_list_header(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length);
int rt_join_view_list_header16(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length);
int rt_join_unique_view_list_header16(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length);

void rt_drop_slice(PackedSlice *slice);
void rt_copy_slice(PackedSlice *dst, const PackedSlice *src);
void rt_move_slice(PackedSlice *dst, PackedSlice *src);
int rt_clone_slice(State *s, PackedSlice *dst, const PackedSlice *src, Type type);
int rt_push_slice(State *s, PackedSlice *slice, uint64_t bits, Type type);
int rt_set_slice(State *s, PackedSlice *slice, uint64_t bits, uint64_t index, unsigned flags);
int rt_view_packed(State *s, PackedSlice *dst, const PackedList *src, const int64_t *bounds, unsigned flags);
int rt_view_slice(State *s, PackedSlice *dst, const PackedSlice *src, const int64_t *bounds, unsigned flags);
int rt_move_view_packed(State *s, PackedSlice *dst, PackedList *src, const int64_t *bounds, unsigned flags);
int rt_move_view_slice(State *s, PackedSlice *dst, PackedSlice *src, const int64_t *bounds, unsigned flags);
void rt_drop_packed(PackedList *list);
void rt_copy_packed(PackedList *dst, const PackedList *src);
void rt_move_packed(PackedList *dst, PackedList *src);
int rt_new_packed(State *s, PackedList *dst, unsigned info);
int rt_new_unique_packed(State *s, PackedList *dst, unsigned info);
int rt_array_unique_packed(State *s, PackedList *dst, const uint64_t *values, uint64_t info);
int reserve_unique_packed(State *s, PackedList *list, size_t extra, size_t width);
int rt_new_unique_rows(State *, PackedList *, const RowLayout *, size_t);
int rt_push_unique_rows(State *, PackedList *, const RowLayout *, const uint64_t *);
int rt_snapshot_unique_rows(State *, PackedList *, const PackedList *, const int64_t *, unsigned, const RowLayout *);
int rt_view_unique_aos_rows(State *, BorrowedSpan *, const PackedList *, const int64_t *, unsigned, const RowLayout *);
int rt_read_aos_row_span(State *, uint64_t *, const BorrowedSpan *, uint64_t, const RowLayout *, unsigned);
int rt_view_anchored_rows(State *, RowWindow *, const PackedList *, const int64_t *, unsigned, const RowLayout *);
int rt_read_anchored_row(State *, uint64_t *, const PackedList *, const RowWindow *, uint64_t, const RowLayout *, unsigned);
int rt_subview_aos_rows(State *, BorrowedSpan *, const BorrowedSpan *, const int64_t *, unsigned, const RowLayout *);
int rt_subview_anchored_rows(State *, RowWindow *, const RowWindow *, const int64_t *, unsigned, const RowLayout *);
int rt_snapshot_aos_row_span(State *, PackedList *, const BorrowedSpan *, const int64_t *, unsigned, const RowLayout *);
int rt_snapshot_anchored_rows(State *, PackedList *, const PackedList *, const int64_t *, unsigned, const RowLayout *);
int rt_read_unique_row(State *, uint64_t *, const PackedList *, uint64_t, const RowLayout *, unsigned);
int rt_write_unique_row(State *, PackedList *, const uint64_t *, uint64_t, const RowLayout *, unsigned);
int rt_insert_unique_row(State *, PackedList *, const uint64_t *, uint64_t, const RowLayout *, unsigned);
int rt_remove_unique_row(State *, uint64_t *, PackedList *, uint64_t, const RowLayout *, unsigned);
int rt_clone_unique_rows(State *, PackedList *, const PackedList *, const RowLayout *);
void release_native_header_rows(PackedList, const RowLayout *);
void release_nested_header_rows(PackedList,const RowLayout *);
void release_recursive_rows(PackedList,const RowLayout *);
void release_recursive_or_header_rows(PackedList,const RowLayout *);
void release_recursive_collection_rows(PackedList,const RowLayout *);
void rt_drop_recursive_rows(PackedList *,const RowLayout *);
void rt_move_recursive_rows(PackedList *,PackedList *,const RowLayout *);
int rt_new_recursive_rows(State *,PackedList *,const RowLayout *,size_t);
int rt_push_recursive_rows(State *,PackedList *,const RowLayout *,const uint64_t *);
int rt_read_recursive_row(State *,uint64_t *,const PackedList *,uint64_t,const RowLayout *,unsigned);
void rt_native_outcome_take_recursive_rows(State *,PackedList *,unsigned,const RowLayout *);

void release_native_collection_rows(PackedList,const RowLayout *);
void rt_drop_nested_header_rows(PackedList *,const RowLayout *);
void rt_move_nested_header_rows(PackedList *,PackedList *,const RowLayout *);
int rt_new_nested_header_rows(State *,PackedList *,const RowLayout *,unsigned);
int rt_clone_nested_header_rows(State *,PackedList *,const PackedList *,const RowLayout *);
int rt_print_nested_header_list(State *,const PackedList *);
int rt_print_nested_header_list16(State *,const PackedList *);
void rt_native_outcome_take_nested_header_rows(State *,PackedList *,unsigned,const RowLayout *);

void rt_drop_native_header_rows(PackedList *, const RowLayout *);
void rt_move_native_header_rows(PackedList *, PackedList *, const RowLayout *);
int rt_new_native_header_rows(State *, PackedList *, const RowLayout *, size_t);
int rt_clone_native_header_rows(State *, PackedList *, const PackedList *, const RowLayout *);
int rt_snapshot_native_header_rows(State *, PackedList *, const PackedList *, const uint64_t *, unsigned);

int rt_extend_unique_rows(State *, PackedList *, const PackedList *, const RowLayout *, const RowLayout *);
int rt_new_unique_order(State *, PackedList *, const PackedList *, unsigned);
int rt_sort_unique_rows(State *, PackedList *, PackedList *, const RowLayout *);
int rt_reverse_unique_rows(State *, PackedList *, const RowLayout *);
int rt_clone_unique_packed(State *s, PackedList *dst, const PackedList *src, Type type);
int rt_clone_unique_span(State *s, PackedList *dst, const unsigned char *data, size_t length, Type type);
int rt_snapshot_unique_span(State *, PackedList *, const unsigned char *, size_t, const int64_t *, unsigned);
int rt_push_unique_packed(State *s, PackedList *list, uint64_t bits, Type type);
int rt_clone_packed(State *s, PackedList *dst, const PackedList *src, Type type);
int rt_push_packed(State *s, PackedList *list, uint64_t bits, Type type);
int rt_set_packed(State *s, PackedList *list, uint64_t bits, uint64_t index, unsigned flags);
bool reserve_units(State *s, Value *text, size_t needed, size_t max, size_t width);
bool reserve_text(State *s, Value *text, size_t needed, size_t max);
bool reserve_whole_text(State *s, unsigned char **header, size_t needed, size_t max);
bool reserve_whole_text16(State *s, unsigned char **header, size_t needed, size_t max);
void release_whole_text(unsigned char *header);
void release_unique_whole_text(unsigned char *header);
void rt_drop_unique_whole_text(unsigned char **header);
void rt_move_unique_whole_text(unsigned char **dst, unsigned char **src);
void rt_release_unique_whole_frame(const void *slots, size_t count);
bool reserve_unique_whole_text(State *s, unsigned char **header, size_t needed, size_t max);
bool reserve_unique_whole_text16(State *s, unsigned char **header, size_t needed, size_t max);
static inline __attribute__((always_inline)) void release_whole_text_selected(unsigned char *header, bool unique) {
    if (unique) release_unique_whole_text(header);
    else release_whole_text(header);
}
void rt_drop_whole_text(unsigned char **header);
void rt_copy_whole_text(unsigned char **dst, unsigned char **src);
void rt_move_whole_text(unsigned char **dst, unsigned char **src);
int rt_format_native_fixed_plain(State *s, unsigned char **dst, const uint64_t *parts, unsigned char *scratch,
                                 unsigned info, const unsigned char *types);
int rt_format_native_fixed(State *s, unsigned char **dst, const uint64_t *parts, unsigned char *scratch,
                           unsigned info, const unsigned char *types);
int rt_format_native_parts_plain(State *s, unsigned char **dst, const uint64_t *parts,
                                 unsigned count, const unsigned char *types);
int rt_format_native_parts(State *s, unsigned char **dst, const uint64_t *parts,
                           unsigned count, const unsigned char *types);
int rt_unique_format_native_parts_plain(State *s, unsigned char **dst, const uint64_t *parts,
                                        unsigned count, const unsigned char *types);
int rt_unique_format_native_parts(State *s, unsigned char **dst, const uint64_t *parts,
                                  unsigned count, const unsigned char *types);
int rt_format_whole_integer(State *s, unsigned char **dst, uint64_t bits, unsigned is_signed);
int rt_unique_format_whole_integer(State *s, unsigned char **dst, uint64_t bits, unsigned is_signed);
int rt_format_whole_flag(State *s, unsigned char **dst, uint64_t bits);
int rt_unique_format_whole_flag(State *s, unsigned char **dst, uint64_t bits);
int rt_format_whole_float(State *s, unsigned char **dst, uint64_t bits, unsigned single);
int rt_unique_format_whole_float(State *s, unsigned char **dst, uint64_t bits, unsigned single);
int rt_input_whole(State *s, unsigned char **dst, unsigned max);
int rt_unique_input_whole(State *s, unsigned char **dst, unsigned max);
ScalarNumber rt_parse_whole_int(State *s, unsigned char *header, Type type);
#define DECLARE_TEXT_SPAN_KERNELS(suffix) \
uint64_t rt_compare_text_span##suffix(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned); \
uint64_t rt_affix_text_span##suffix(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned); \
ScalarNumber rt_find_text_span##suffix(State *, const unsigned char *, size_t, const unsigned char *, size_t); \
uint64_t rt_count_text_span##suffix(State *, const unsigned char *, size_t, const unsigned char *, size_t); \
uint64_t rt_contains_text_span##suffix(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned);
DECLARE_TEXT_SPAN_KERNELS()
DECLARE_TEXT_SPAN_KERNELS(_target)
DECLARE_TEXT_SPAN_KERNELS(_auto)
#undef DECLARE_TEXT_SPAN_KERNELS
uint64_t rt_compare_whole(State *s, unsigned char *a, unsigned char *b, unsigned info);
uint64_t rt_compare_whole_target(State *s, unsigned char *a, unsigned char *b, unsigned info);
uint64_t rt_compare_whole_auto(State *s, unsigned char *a, unsigned char *b, unsigned info);
uint64_t rt_affix_whole(State *s, unsigned char *text, unsigned char *pattern, unsigned info);
uint64_t rt_affix_whole_target(State *s, unsigned char *text, unsigned char *pattern, unsigned info);
uint64_t rt_affix_whole_auto(State *s, unsigned char *text, unsigned char *pattern, unsigned info);
ScalarNumber rt_find_whole(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_count_whole(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_contains_whole(State *s, unsigned char *needle, unsigned char *text, unsigned invert);
ScalarNumber rt_find_whole_target(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_count_whole_target(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_contains_whole_target(State *s, unsigned char *needle, unsigned char *text, unsigned invert);
ScalarNumber rt_find_whole_auto(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_count_whole_auto(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_contains_whole_auto(State *s, unsigned char *needle, unsigned char *text, unsigned invert);
int rt_join_whole(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info);
int rt_unique_join_whole(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info);
int rt_unique_extend_self_parts(State *s, unsigned char **dst, unsigned char *const *parts, unsigned count, uint64_t self_parts);
int rt_concat_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_unique_concat_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_concat_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_unique_concat_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_extend_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_unique_extend_wide_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_extend_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_unique_extend_text_spans(State *s, unsigned char **dst, const TextBytes *parts, unsigned count);
int rt_view_text_span(State *s, TextBytes *dst, const unsigned char *data, size_t length, const int64_t *bounds, unsigned flags);
int rt_view_text_span16(State *s, TextBytes *dst, const unsigned char *data, size_t length, const int64_t *bounds, unsigned flags);
int rt_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b);
int rt_unique_concat_whole(State *s, unsigned char **dst, unsigned char *a, unsigned char *b);
int rt_extend_whole(State *s, unsigned char **dst, unsigned char *suffix);
int rt_unique_extend_whole(State *s, unsigned char **dst, unsigned char *suffix);
int rt_unique_extend_self(State *s, unsigned char **dst, unsigned char *suffix);
int rt_text_extend(State *s, Value *dst, Value *source, Value *suffix);
int rt_text_set(State *s, Value *base, Value *value, Value *index, unsigned flags);
int rt_text_repeat(State *s, Value *dst, Value *text, Value *count, unsigned type);
int rt_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                     size_t units, uint64_t times, unsigned info);
int rt_unique_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                            size_t units, uint64_t times, unsigned info);
int rt_move_repeat_native(State *s, unsigned char **dst, unsigned char **src,
                          uint64_t times, unsigned info);
int duplicate(State *s, Value *dst, Value source, size_t capacity, Type list);
int compare_value(Type type, Value a, Value b);
int unique(State *s, Value *v, size_t extra, Type type);
typedef size_t (*CountByte)(const unsigned char *, size_t, unsigned char);
typedef int (*CompareBytes)(const unsigned char *, const unsigned char *, size_t);
typedef size_t (*AsciiSpan)(const unsigned char *, size_t);
FindByte select_find(State *s);
CountByte select_count(State *s);
size_t count_byte_baseline(const unsigned char *p, size_t n, unsigned char byte);
size_t count_byte_target(const unsigned char *p, size_t n, unsigned char byte);
CompareBytes select_compare(State *s);
AsciiSpan select_ascii(State *s);
size_t find_byte_target(const unsigned char *p, size_t n, unsigned char byte) __attribute__((visibility("hidden")));
int compare_bytes_target(const unsigned char *a, const unsigned char *b, size_t n) __attribute__((visibility("hidden")));
size_t ascii_span_target(const unsigned char *p, size_t n) __attribute__((visibility("hidden")));
size_t ascii_span(const unsigned char *p, size_t n) __attribute__((visibility("hidden")));
size_t find_byte(unsigned cpu, const unsigned char *p, size_t n, unsigned char byte);
size_t find_byte_baseline(const unsigned char *p, size_t n, unsigned char byte) __attribute__((visibility("hidden")));
int compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) __attribute__((visibility("hidden")));
bool print_wide(Value v, Type type);
Reason format_wide(unsigned char *out, size_t *pos, Value v, Type type);
bool write_all(int fd, Value text);
int rt_output_zf(int fd, const unsigned char *data, size_t length);
int rt_print_whole(State *s, const unsigned char *header);
int rt_print_native16(State *s, const unsigned char *text, size_t length);
#define NATIVE_TRIM_PROTO(suffix) \
TextBytes rt_trim_native##suffix(const unsigned char *data, size_t length, unsigned op); \
TextBytes rt_trim_set_native##suffix(const unsigned char *data, size_t length, \
                                    const unsigned char *set, size_t set_length, unsigned op);
NATIVE_TRIM_PROTO(_byte)
NATIVE_TRIM_PROTO(8)
NATIVE_TRIM_PROTO(16)
#undef NATIVE_TRIM_PROTO
#define NATIVE_REPLACE_PROTO(prefix, suffix) \
int rt_##prefix##replace_whole##suffix(State *s, unsigned char **dst, unsigned char *text, \
                             unsigned char *query, unsigned char *replacement); \
int rt_##prefix##replace_spans##suffix(State *s, unsigned char **dst, const TextBytes *parts);
NATIVE_REPLACE_PROTO(, )
NATIVE_REPLACE_PROTO(, _target)
NATIVE_REPLACE_PROTO(, _auto)
NATIVE_REPLACE_PROTO(, 16)
NATIVE_REPLACE_PROTO(unique_, )
NATIVE_REPLACE_PROTO(unique_, _target)
NATIVE_REPLACE_PROTO(unique_, _auto)
NATIVE_REPLACE_PROTO(unique_, 16)
#undef NATIVE_REPLACE_PROTO
int rt_validate_span(State *s, const unsigned char *data, size_t length, Type type);
int rt_validate_span_target(State *s, const unsigned char *data, size_t length, Type type);
int rt_validate_span_auto(State *s, const unsigned char *data, size_t length, Type type);
int rt_clone_native_text(State *, unsigned char **, const unsigned char *, size_t);
int rt_unique_fixed_text(State *, unsigned char **, const unsigned char *, size_t, unsigned, unsigned);
int rt_unique_clone_native_text(State *, unsigned char **, const unsigned char *, size_t);
int rt_clone_native_text16(State *, unsigned char **, const unsigned char *, size_t);
int rt_unique_clone_native_text16(State *, unsigned char **, const unsigned char *, size_t);
int rt_reversed(State *s, Value *dst, Value *v, Value *arg, unsigned info);
int rt_reverse_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_unique_reverse_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_reverse_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_unique_reverse_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_reverse_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_unique_reverse_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length);
int rt_case_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_unique_case_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_case_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_unique_case_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_case_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_unique_case_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper);
int rt_transcode_native(State *s, unsigned char **dst, const unsigned char *src, size_t n, Type type);
int rt_unique_transcode_native(State *s, unsigned char **dst, const unsigned char *src, size_t n, Type type);
uint64_t rt_compare_whole16(State *s, unsigned char *a, unsigned char *b, unsigned info);
uint64_t rt_compare_wide_span(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned);
uint64_t rt_affix_wide_span(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned);
ScalarNumber rt_find_wide_span(State *, const unsigned char *, size_t, const unsigned char *, size_t);
uint64_t rt_count_wide_span(State *, const unsigned char *, size_t, const unsigned char *, size_t);
uint64_t rt_contains_wide_span(State *, const unsigned char *, size_t, const unsigned char *, size_t, unsigned);

uint64_t rt_affix_whole16(State *s, unsigned char *text, unsigned char *pattern, unsigned info);
ScalarNumber rt_find_whole16(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_count_whole16(State *s, unsigned char *text, unsigned char *needle);
uint64_t rt_contains_whole16(State *s, unsigned char *needle, unsigned char *text, unsigned invert);
int rt_extend_whole16(State *s, unsigned char **dst, unsigned char *suffix);
int rt_unique_extend_whole16(State *s, unsigned char **dst, unsigned char *suffix);
int rt_unique_extend_self16(State *s, unsigned char **dst, unsigned char *suffix);
int rt_concat_whole16(State *s, unsigned char **dst, unsigned char *a, unsigned char *b);
int rt_unique_concat_whole16(State *s, unsigned char **dst, unsigned char *a, unsigned char *b);
int rt_join_whole16(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info);
int rt_unique_join_whole16(State *s, unsigned char **dst, unsigned char *const *parts, unsigned info);
int rt_unique_extend_self_parts16(State *s, unsigned char **dst, unsigned char *const *parts, unsigned count, uint64_t self_parts);
int rt_print_text_span(State *s, const unsigned char *text, size_t length);
#ifdef QS_THREADS
int rt_thread_print_whole_end(State *s, const unsigned char *header);
int rt_thread_print_span_end(State *s, const unsigned char *text, size_t length);
#endif
ScalarNumber rt_input_int(State *s, unsigned info);
ScalarNumber rt_parse_int(State *s, const unsigned char *text, int64_t length, Type type);
ScalarNumber rt_unit_parse_native(State *s, const unsigned char *source, int64_t length,
                                   unsigned char *suffix, Type scalar);
ScalarNumber rt_unit_parse_whole(State *s, unsigned char *source, unsigned char *suffix, Type scalar);
ScalarNumber rt_unit_scale_integer(State *s, uint64_t bits, uint64_t numerator, uint64_t denominator, unsigned info);
ScalarNumber rt_pow_mod_native(State *s, uint64_t base, uint64_t exponent, uint64_t modulus, unsigned info);
uint64_t rt_fma_native(State *s, uint64_t x, uint64_t y, uint64_t z, unsigned info);
ScalarNumber rt_unit_scale_real(State *s, uint64_t bits, uint64_t numerator, uint64_t denominator, unsigned info);
ScalarNumber rt_unit_parse_spans(State *s, const unsigned char *source, int64_t length,
                                 const unsigned char *suffix, int64_t suffix_length, Type scalar);
int rt_print_flag(State *s, uint64_t bits);
int rt_print_word(State *s, uint64_t bits, unsigned is_signed);
int rt_print_float(State *s, uint64_t bits, unsigned single);
typedef int PackedPrint(State *, const unsigned char *, size_t);
PackedPrint rt_print_packed_bool, rt_print_packed_i8, rt_print_packed_u8, rt_print_packed_i16,
            rt_print_packed_u16, rt_print_packed_i32, rt_print_packed_u32, rt_print_packed_i64,
            rt_print_packed_u64, rt_print_packed_f32, rt_print_packed_f64;
int rt_append(State *s, Value *dst, Value *v, Value *unused, unsigned type);
int rt_extend(State *s, Value *dst, Value *src, Value *unused, unsigned type);
int rt_stack_args(State *s, Value *dst, Value *inputs, unsigned char *data, uint64_t info, uint64_t spreads);
void rt_zero_native_array(State *s, unsigned char *data, size_t bytes);
int rt_array(State *s, Value *dst, Value *source, unsigned char *storage, uint64_t info, const RowLayout *layout);
int rt_stack_rows(State *s, Value *dst, Value *inputs, unsigned char *storage, uint64_t info, uint64_t spreads);
int rt_rows_new(State *s, Value *dst, const RowLayout *layout, Value *unused, unsigned capacity);
void rt_rows_clear(State *s, Value *dst);
int rt_rows_clone(State *s, Value *dst, Value *source);
int rt_rows_get(State *s, Value *dst, Value *base, Value *index, unsigned flags);
int rt_rows_set(State *s, Value *base, Value *src, Value *index, unsigned flags);
int rt_rows_set_bits(State *s, Value *base, uint64_t bits, uint64_t index, unsigned flags);
int row_projection(State *s, Value *base, Value *value, int64_t index, unsigned slot, bool write);
int rt_project_address(State *s, Value *dst, Value *base, Value *index, unsigned flags);
void rt_nodes_open(State *s, NodeAnchor *anchor);
void rt_nodes_open_owned(State *s, NodeAnchor *anchor);
void rt_nodes_close(State *s, NodeAnchor *anchor);
ScalarNumber rt_node_new(State *s, NodeAnchor *anchor, unsigned bytes);
ScalarNumber rt_node_new_owned(State *s, NodeAnchor *anchor, const NodeLayout *layout, unsigned bytes);
void rt_node_free_owned(State *s, uintptr_t address);
void rt_node_read(State *s, Value *dst, uintptr_t address, unsigned offset);
void rt_node_write(State *s, uintptr_t address, Value *src, unsigned offset);
void rt_arena_reset(State *s, NodeAnchor *anchor);
void rt_node_free(State *s, uintptr_t address);
int rt_project_get(State *s, Value *dst, Value *address, Value *ignored, unsigned offset);
int rt_project_set(State *s, Value *address, Value *src, Value *ignored, unsigned offset);
void rt_project_equal(State *s, Value *dst, Value *a, Value *b, unsigned invert);
int rt_rows_append(State *s, Value *base, Value *src);
int rt_rows_extend(State *s, Value *base, Value *src);
int rt_rows_insert(State *s, Value *base, Value *src, Value *index, unsigned flags);
int rt_rows_remove(State *s, Value *dst, Value *base, Value *index, unsigned flags);
int rt_rows_reverse(State *s, Value *base);
int rt_rows_order(State *s, Value *dst, Value *base, Value *unused, unsigned initialize);
int rt_rows_sort(State *s, Value *base, Value *order);
int rt_view(State *s, Value *dst, Value *base, Value *bounds, unsigned flags);
int rt_view_words(State *s, Value *dst, Value *base, const int64_t *bounds, unsigned flags);

#endif
