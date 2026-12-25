#ifndef QS_TYPES_H
#define QS_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned Type;

typedef struct {
    uint32_t heap, stack, depth, depth_reason;
} Limits;

enum {
    SLOT_SIZE = 32, WHOLE_SLOT_SIZE = 8, FRAME_HEADER = 48, FRAME_DUTIES = 32, FRAME_RESERVE = 128, MAX_STACK = 512 << 10,
    STACK_RECOVERY = 16384, CLEANUP_RESERVE = 1024, THREAD_CORES = 8192,
    STACK_GRANULE = 4096, INPUT_BYTES = 4096, START_CPU_MASK = 7, START_READER = 8,
    TASK_RESERVE = 2048, TASK_STATE = 1 << 30
};

/*@ requires slots <= MAX_STACK / SLOT_SIZE;
    requires whole <= (MAX_STACK - slots * SLOT_SIZE) / WHOLE_SLOT_SIZE;
    assigns \nothing;
    ensures \result == slots * SLOT_SIZE + whole * WHOLE_SLOT_SIZE;
    ensures \result <= MAX_STACK;
*/
static inline size_t whole_slot_offset(size_t slots, size_t whole) {
    return slots * SLOT_SIZE + whole * WHOLE_SLOT_SIZE;
}

/*@ requires slots <= MAX_STACK / SLOT_SIZE;
    requires whole <= (MAX_STACK - slots * SLOT_SIZE) / WHOLE_SLOT_SIZE;
    assigns \nothing;
    ensures \result * 8 == slots * SLOT_SIZE + whole * WHOLE_SLOT_SIZE;
    ensures \result * 8 <= MAX_STACK;
*/
static inline size_t frame_zero_words(size_t slots, size_t whole) {
    return whole_slot_offset(slots, whole) / sizeof(uint64_t);
}

/*@ requires slots <= MAX_STACK / SLOT_SIZE;
    requires whole <= (MAX_STACK - slots * SLOT_SIZE) / WHOLE_SLOT_SIZE;
    requires packed <= ((MAX_STACK - slots * SLOT_SIZE) / WHOLE_SLOT_SIZE - whole) / 2;
    assigns \nothing;
    ensures \result == slots * SLOT_SIZE + (whole + packed * 2) * WHOLE_SLOT_SIZE;
    ensures \result <= MAX_STACK;
*/
static inline size_t packed_slot_offset(size_t slots, size_t whole, size_t packed) {
    return whole_slot_offset(slots, whole + 2 * packed);
}

/*@ requires bytes <= MAX_STACK && bytes % 8 == 0;
    assigns \nothing;
    ensures \result >= bytes && \result <= bytes + 8;
    ensures \result % 16 == 0;
*/
static inline size_t scalar_outgoing_size(size_t bytes) {
    return (bytes + 15) & ~(size_t)15;
}

static inline size_t typed_argument_offset(size_t slot) {
    return slot * sizeof(uint64_t);
}

static inline size_t typed_argument_bytes(size_t slots) {
    return scalar_outgoing_size(typed_argument_offset(slots));
}

static inline uint64_t typed_argument_pair_mask(uint64_t lists, uint64_t fixed, uint64_t text_spans) {
    return (lists & ~fixed) | text_spans;
}

static inline size_t typed_argument_packet_word(uint64_t pairs, size_t slot) {
    uint64_t prefix = slot >= 64 ? pairs : pairs & ((UINT64_C(1) << slot) - 1);
    return slot + (size_t)__builtin_popcountll(prefix);
}

static inline size_t typed_argument_packet_offset(uint64_t pairs, size_t slot) {
    return typed_argument_offset(typed_argument_packet_word(pairs, slot));
}

static inline size_t typed_argument_packet_bytes(uint64_t pairs, size_t slots) {
    return typed_argument_bytes(typed_argument_packet_word(pairs, slots));
}

/*@ requires used <= MAX_STACK;
    requires odd <= 1;
    assigns \nothing;
    ensures \result >= used && \result < used + 16;
*/
static inline size_t scalar_aligned_frame(size_t used, bool save_base, unsigned odd) {
    unsigned alignment = save_base ? odd * 8 : 0;
    return ((used + alignment + 15) & ~(size_t)15) - alignment;
}

/*@ requires spills <= MAX_STACK / 8;
    requires saved <= 3;
    assigns \nothing;
    ensures \result >= spills * 8 + FRAME_RESERVE;
*/
static inline size_t compact_call_frame(size_t spills, unsigned saved) {
    return ((spills * 8 + 23) & ~(size_t)15) + 8 * (3 + saved) + FRAME_RESERVE;
}

static inline size_t tail_bytes(unsigned slots) {
    return (size_t)slots * SLOT_SIZE + 2 * FRAME_RESERVE;
}

// A scalar tail component needs only the largest argument packet.
// The slot count includes the historical exchange header; native
// words need neither a header nor a per-transfer length.
static inline size_t word_tail_bytes(unsigned slots) {
    return typed_argument_bytes(slots ? slots - 1 : 0) + 2 * FRAME_RESERVE;
}

static inline size_t native_outcome_tail_bytes(unsigned slots) {
    // Seventh C argument and the entry stub's additional return address.
    return word_tail_bytes(slots) + 16;
}

static inline size_t native_owned_text_tail_bytes(unsigned slots, unsigned owners) {
    return native_outcome_tail_bytes(slots + owners);
}

enum {
    UNKNOWN, VOID, BOOL, I8, U8, I16, U16, I32, U32, I64, U64,
    F32, F64, ASCII, UTF8, STR, NEVER, UNION_SLOT,
    VF2, VF3, VF4, VF8, VD2, VD3, VD4, VI2, VI3, VI4, VM2, VM3, VM4, VM8,
    VF16 = 50, VD8, VM16, ATOMIC_REF,
    ASCII_VIEW, UTF8_VIEW, STR_VIEW, UTF16_VIEW,
    WRAP = 32, UTF16 = WRAP | STR, LIST = 64, TAINT = 128
};

enum {
    OK = 0, NONE = 1, ERROR = 2, PANIC = 4, OTHERWISE = 8
};

enum { TEXT_PARTS = 65535, GROW_TEXT = 65536, WIDE_TEXT = 131072 };
enum { HOST_NOW, HOST_MONOTONIC, HOST_SLEEP };

enum {
    ARRAY_ELEMENTS, ARRAY_ZERO, ARRAY_COPY, ARRAY_CHARS, ARRAY_TEXT, ARRAY_VALUES,
    PACK_OWNED = 1 << 16, PACK_LAZY = 1 << 17
};

typedef enum {
    R_OK, P_OVERFLOW, P_ZERO, P_SHIFT, P_CAST, P_ASSERT, P_LOOP, P_STACK, P_INDEX,
    P_DEPTH, P_PRE, P_POST, P_INVARIANT, P_PRECHECK, P_CUSTOM, P_COUNT,
    E_MEMORY = P_COUNT, E_ENCODING, E_SEPARATOR, E_WRITE, E_READ, E_DEEP, E_LONG, E_INTEGER,
    E_RANDOM, E_BUDGET, E_DENIED, E_REVOKED, E_PANICKED, E_BAD_VALUE, E_CUSTOM,
    R_ABSENT, R_COUNT
} Reason;

enum {
    PANIC_MASK = (1u << P_COUNT) - 2,
    ERROR_MASK = (1u << R_ABSENT) - (1u << E_MEMORY)
};

#define ABSENT_MASK (1u << R_ABSENT)

_Static_assert(R_COUNT <= 32, "outcome masks fit 32 bits");

static inline unsigned families(unsigned reasons) {
    return (reasons & PANIC_MASK ? PANIC : 0) | (reasons & ERROR_MASK ? ERROR : 0) |
           (reasons & ABSENT_MASK ? NONE : 0);
}

static inline unsigned family_mask(unsigned tag) {
    return tag == PANIC ? PANIC_MASK : tag == ERROR ? ERROR_MASK : tag == NONE ? ABSENT_MASK : 0;
}

#define QS_REASON_NAMES(X) \
    X(P_OVERFLOW, "IntegerOverflow") \
    X(P_ZERO, "DivisionByZero") \
    X(P_SHIFT, "InvalidShift") \
    X(P_CAST, "CastOutOfRange") \
    X(P_ASSERT, "AssertionFailed") \
    X(P_LOOP, "LoopBoundExceeded") \
    X(P_STACK, "StackOverflow") \
    X(P_INDEX, "OutOfBounds") \
    X(P_DEPTH, "RecursionLimitExceeded") \
    X(P_PRE, "PreconditionFailed") \
    X(P_POST, "PostconditionFailed") \
    X(P_INVARIANT, "InvariantFailed") \
    X(P_PRECHECK, "PrecheckFailed") \
    X(E_MEMORY, "OutOfMemory") \
    X(E_ENCODING, "InvalidEncoding") \
    X(E_SEPARATOR, "EmptySeparator") \
    X(E_WRITE, "WriteFailed") \
    X(E_READ, "ReadFailed") \
    X(E_DEEP, "TooDeep") \
    X(E_LONG, "TooLong") \
    X(E_INTEGER, "InvalidInteger") \
    X(E_RANDOM, "RandomFailed") \
    X(E_BUDGET, "OverBudget") \
    X(E_DENIED, "Denied") \
    X(E_REVOKED, "Revoked") \
    X(E_PANICKED, "Panicked") \
    X(E_BAD_VALUE, "BadValue") \
    X(R_ABSENT, "")

/* The fixed diagnostic vocabulary has one immutable packed data
 * table. A reason code indexes a byte offset and a five-bit length;
 * no string scan or runtime-owned descriptor is required. */
typedef struct {
    char fallback[sizeof("str")];
#define QS_REASON_FIELD(code, text) char name_##code[sizeof(text)];
    QS_REASON_NAMES(QS_REASON_FIELD)
#undef QS_REASON_FIELD
} ReasonNames;

static const ReasonNames reason_names = {
    .fallback = "str",
#define QS_REASON_DATA(code, text) .name_##code = text,
    QS_REASON_NAMES(QS_REASON_DATA)
#undef QS_REASON_DATA
};

enum { REASON_LENGTH_BITS = 5, REASON_LENGTH_MASK = (1u << REASON_LENGTH_BITS) - 1 };
_Static_assert(sizeof(ReasonNames) <= (UINT16_MAX >> REASON_LENGTH_BITS) + 1, "reason name offsets fit");
#define QS_REASON_WIDTH(code, text) _Static_assert(sizeof(text)-1 <= REASON_LENGTH_MASK, "reason name length fits");
QS_REASON_NAMES(QS_REASON_WIDTH)
#undef QS_REASON_WIDTH

static const uint16_t reason_name_info[R_COUNT] = {
    [R_OK] = sizeof("str") - 1,
    [P_CUSTOM] = sizeof("str") - 1,
    [E_CUSTOM] = sizeof("str") - 1,
#define QS_REASON_INFO(code, text) [code] = (offsetof(ReasonNames,name_##code) << REASON_LENGTH_BITS) | (sizeof(text)-1),
    QS_REASON_NAMES(QS_REASON_INFO)
#undef QS_REASON_INFO
};

static inline uint16_t reason_info(Reason p) {
    unsigned index=(unsigned)p;
    return index < R_COUNT ? reason_name_info[index] : (uint16_t)(sizeof("str")-1);
}

static inline const char *reason_name(Reason p) {
    return (const char *)&reason_names + (reason_info(p) >> REASON_LENGTH_BITS);
}

static inline size_t reason_name_length(Reason p) {
    return reason_info(p) & REASON_LENGTH_MASK;
}

/* Materialize immutable whole headers only in images that need a
 * code-to-string continuation. Uniform cells avoid a second offset
 * lookup and give the header and suffix a single verifiable layout. */
typedef struct { size_t count; char bytes[24]; } ReasonHeader;
_Static_assert(offsetof(ReasonHeader, bytes) == sizeof(size_t), "whole reason header layout");
#define QS_REASON_HEADER_WIDTH(code, text) _Static_assert(sizeof(text) <= sizeof(((ReasonHeader *)0)->bytes), "reason header text fits");
QS_REASON_NAMES(QS_REASON_HEADER_WIDTH)
#undef QS_REASON_HEADER_WIDTH
static const ReasonHeader reason_headers[R_COUNT] = {
    [R_OK] = {sizeof("str")-1, "str"},
    [P_CUSTOM] = {sizeof("str")-1, "str"},
    [E_CUSTOM] = {sizeof("str")-1, "str"},
#define QS_REASON_HEADER_DATA(code, text) [code] = {sizeof(text)-1, text},
    QS_REASON_NAMES(QS_REASON_HEADER_DATA)
#undef QS_REASON_HEADER_DATA
};

static inline const unsigned char *reason_name_header(Reason p) {
    unsigned index = (unsigned)p;
    return (const unsigned char *)&reason_headers[index < R_COUNT ? index : R_OK];
}
#undef QS_REASON_NAMES

typedef enum {
    ADD, SUB, MUL, DIV, FLOOR_DIV, MOD, LEFT, RIGHT, BIT_AND, BIT_OR, BIT_XOR,
    EQ, NE, LT, LE, GT, GE, NEG, INVERT, NOT, POS, CONTAINS
} Operator;

enum {
    UPPER, LOWER, STRIP, LSTRIP, RSTRIP, STARTS, ENDS, SPLIT, JOIN, REPLACE, LINES, VALIDATE, TEXT_REVERSED
};

enum { SUM, MINIMUM, MAXIMUM };
enum { MAX_SPLIT = 16 };
enum { MAX_VECTOR_LANES = 16 };

typedef struct {
    uint16_t count;
    uint16_t fields[];
} NodeLayout;

static inline size_t node_layout_bytes(unsigned count) {
    return sizeof(NodeLayout) + count * sizeof(uint16_t);
}
enum { WIDE_SUM_BYTES = 128, WIDE_FIND_BYTES = 64, WIDE_COMPARE_BYTES = 32, WIDE_VALIDATE_BYTES = 64 };
enum { SCOPE_FUEL, SCOPE_ARENA, SCOPE_POOL, SCOPE_AUTHORITY, SCOPE_NODE, SCOPE_INTERLEAVE, SCOPE_SCHEDULER };
enum { NUMA_LOCAL, NUMA_INTERLEAVE, NUMA_BIND, NUMA_NODES = 1024 };

static inline bool placed_scope(unsigned kind) {
    return kind == SCOPE_NODE || kind == SCOPE_INTERLEAVE;
}

enum { DB_FULL, DB_TX, DB_READER, DB_FILTERED, DB_HANDLE, DB_ROWS, DB_VIEW, DB_KINDS };

enum { DB_MAX_FIELDS = 64 };

static inline unsigned db_layout(unsigned width, unsigned key, unsigned owner, unsigned tenant, unsigned viewer) {
    return (width - 1) | (key << 6) | (owner << 12) | (tenant << 18) | ((viewer - 1) << 24);
}

enum {
    RELATIVE = 1 << 8, OMIT_START = 1 << 9, OMIT_END = 1 << 10,
    REL_END = 1 << 11, STREAM_STORE = 1 << 13
};

enum {
    LIST_LEVEL = 1u << 26, MAX_LIST_DEPTH = 16, LIST_LEVELS = (MAX_LIST_DEPTH - 1) * LIST_LEVEL
};

enum {
    TABLE_TYPE = 1u << 30, FLAT_TABLE = 1u << 25, TABLE_FIXED = 1
};

enum {
    POINTER_TYPE = 1u << 21, CONST_POINTER = 1u << 22, RESTRICT_POINTER = 1u << 23,
    TYPE_VARIABLE = 1u << 24, INDEX_POINTER = 1u << 25, OPTIONAL_POINTER = 1u << 26
};

static inline bool pointer_type(Type type) {
    return (type & ~(OPTIONAL_POINTER | INDEX_POINTER | TYPE_VARIABLE | RESTRICT_POINTER |
                     CONST_POINTER | (POINTER_TYPE - 1))) == POINTER_TYPE;
}

static inline Type pointee(Type type) {
    return type & (TYPE_VARIABLE | (POINTER_TYPE - 1));
}

static inline Type borrow_pointer_type(Type target, Type source, bool indexed, bool read_only) {
    return POINTER_TYPE | target | (source & (CONST_POINTER | INDEX_POINTER)) |
           (indexed ? INDEX_POINTER : 0) | (read_only ? CONST_POINTER : 0);
}

static inline unsigned projected_width(uint64_t info) {
    return (unsigned)(info >> 16) & 32767;
}

static inline int projected_slots(uint64_t info) {
    unsigned width = projected_width(info);
    return 1 + (width ? (int)width : 1);
}

enum { LOOKUP_VALUE, LOOKUP_MEMBER, LOOKUP_ABSENT };
enum { TABLE_UNION, TABLE_INTERSECTION, TABLE_DIFFERENCE, TABLE_VALUES = 1 << 8 };

static inline bool table_type(Type t) {
    return (t & TABLE_TYPE) != 0;
}

static inline Type table_key(Type t) {
    return ((t >> 8) & 255) | (t & TAINT);
}

static inline Type table_item(Type t) {
    Type value = (t >> 16) & 255;
    return value ? value | (t & (LIST_LEVELS | TAINT)) : UNKNOWN;
}

static inline Type table_taint(Type t) {
    return (t | (t >> 8) | (t >> 16)) & TAINT;
}

static inline bool table_scalar(Type type) {
    return (type & ~(Type)TAINT) == BOOL || (type & ~(Type)TAINT) == UTF16 ||
           ((type & ~(Type)(WRAP | TAINT)) >= I8 && (type & ~(Type)(WRAP | TAINT)) <= U64) ||
           ((type & ~(Type)TAINT) >= F32 && (type & ~(Type)TAINT) <= STR);
}

static inline Type table_layout(Type key, Type value, bool flat) {
    return TABLE_TYPE | (flat ? FLAT_TABLE : 0) | (key << 8) | ((value & 255) << 16) | (value & LIST_LEVELS);
}

static inline unsigned list_depth(Type t) {
    return (t & LIST) ? 1 + (t & LIST_LEVELS) / LIST_LEVEL : 0;
}

static inline Type list_leaf(Type t) {
    return t & ~(LIST | LIST_LEVELS);
}

static inline bool valid_table_type(Type type) {
    Type t = type & ~TAINT;
    Type key = table_key(t), value = table_item(t);
    if (!table_scalar(key) || (value && !table_scalar(list_leaf(value)))) return false;
    if (!(value & LIST) && (value & LIST_LEVELS)) return false;
    return t == table_layout(key, value, (t & FLAT_TABLE) != 0);
}

static inline Type instruction_type(uint64_t info) {
    return (Type)info & (255 | LIST_LEVELS);
}

static inline Type list_info(Type t) {
    return (t & LIST) && (t & LIST_LEVELS) && (t & ~(Type)(255 | LIST_LEVELS)) ? instruction_type(t) : t;
}

static inline unsigned stack_count(uint64_t info) {
    return (unsigned)(info >> 8) & 255;
}

static inline unsigned array_mode(uint64_t info) {
    return (unsigned)(info >> 8) & 255;
}

static inline unsigned list_reserve(unsigned info) {
    return (info & ~LIST_LEVELS) >> 8;
}

static inline bool text_view_type(Type type) {
    Type raw = type & ~TAINT;
    return raw >= ASCII_VIEW && raw <= UTF16_VIEW;
}

static inline Type whole_text_type(Type t) {
    Type raw = t & ~TAINT;
    if (raw == UTF16_VIEW) return UTF16 | (t & TAINT);
    if (raw >= ASCII_VIEW && raw <= STR_VIEW) return (ASCII + raw - ASCII_VIEW) | (t & TAINT);
    return t;
}

static inline Type physical_text_leaf(Type t) {
    Type leaf = t & (255u & ~LIST);
    return (t & ~(255u & ~LIST)) | whole_text_type(leaf);
}

static inline Type immutable_text_type(Type t) {
    Type raw = whole_text_type(t) & ~TAINT;
    if (raw == UTF16) return UTF16_VIEW | (t & TAINT);
    if (raw >= ASCII && raw <= STR) return (ASCII_VIEW + raw - ASCII) | (t & TAINT);
    return t;
}

static inline Type unqualified(Type t) {
#ifdef QS_RUNTIME_PHYSICAL_TYPES
    return t & ~TAINT;
#else
    return whole_text_type(t) & ~TAINT;
#endif
}

static inline bool vector_type(Type t) {
    Type base = unqualified(t);
    return (base >= VF2 && base <= VM8) || (base >= VF16 && base <= VM16);
}

static inline bool mask_type(Type t) {
    Type base = unqualified(t);
    return (base >= VM2 && base <= VM8) || base == VM16;
}

static inline Type vector_scalar(Type t) {
    Type base = unqualified(t);
    if (base >= VF16) return base == VF16 ? F32 : base == VD8 ? F64 : BOOL;
    return base <= VF8 ? F32 : base <= VD4 ? F64 : base <= VI4 ? I32 : BOOL;
}

static inline int vector_lanes(Type t) {
    static const int lanes[] = {2, 3, 4, 8, 2, 3, 4, 2, 3, 4, 2, 3, 4, 8};
    Type base = unqualified(t);
    if (base >= VF16) return base == VD8 ? 8 : 16;
    return base >= VF2 && base <= VM8 ? lanes[base - VF2] : 0;
}

static inline unsigned vector_bytes(Type t) {
    unsigned lanes = (unsigned)vector_lanes(t);
    return (lanes == 3 ? 4 : lanes) * (vector_scalar(t) == F64 ? 8 : 4);
}

static inline Type vector_mask(Type t) {
    int lanes = vector_lanes(t);
    return lanes == 16 ? VM16 : lanes == 8 ? VM8 : VM2 + (Type)(lanes - 2);
}

static inline bool integer(Type t) {
    return (unqualified(t) & ~WRAP) >= I8 && (unqualified(t) & ~WRAP) <= U64;
}

static inline bool floating(Type t) {
    return unqualified(t) == F32 || unqualified(t) == F64;
}

static inline bool plain_scalar_table_type(Type t) {
    if (!table_type(t)) return false;
    Type k = table_key(t), v = table_item(t);
    return (integer(k) || floating(k) || unqualified(k) == BOOL) &&
           (!v || integer(v) || floating(v) || unqualified(v) == BOOL);
}




static inline bool byte_string(Type t) {
    return unqualified(t) >= ASCII && unqualified(t) <= STR;
}

static inline bool wide_string(Type t) {
    return unqualified(t) == UTF16;
}

static inline bool string(Type t) {
    return byte_string(t) || wide_string(t);
}

/* Header-pointer text keys may be statically immortal or uniquely owned.
 * The compiler proves the lifetime mode; this predicate checks the shape. */
static inline bool native_text_key_table_type(Type t) {
    if (!table_type(t)) return false;
    Type k = table_key(t), v = table_item(t);
    return string(k) && !text_view_type(k) &&
           (!v || integer(v) || floating(v) || unqualified(v) == BOOL);
}

/* Native scalar-key table with statically immortal text items. */
static inline bool native_text_item_table_type(Type t) {
    if (!table_type(t)) return false;
    Type k = table_key(t), v = table_item(t);
    return (integer(k) || floating(k) || unqualified(k) == BOOL) &&
           string(v) && !text_view_type(v);
}

static inline size_t text_width(Type t) {
    return wide_string(t) ? 2 : 1;
}

static inline bool sequence(Type t) {
    return string(t) || (t & LIST);
}

static inline bool owned_type(Type t) {
    return sequence(t) || table_type(t);
}

static inline bool unsigned_type(Type t) {
    return integer(t) && (t & 1) == 0;
}

static inline unsigned width(Type t) {
    return 8u << (((unqualified(t) & ~WRAP) - I8) / 2);
}

static inline unsigned formatted_width(Type t) {
    static const unsigned char maximums[] = {5, 4, 3, 6, 5, 11, 10, 20, 20, 21, 24};
    Type scalar = unqualified(t) & ~WRAP;
    return scalar >= BOOL && scalar <= F64 ? maximums[scalar - BOOL] : 0;
}

static inline unsigned element_bytes(Type element_type) {
    Type type = unqualified(element_type) & ~WRAP;
    if (type == BOOL) return 1;
    if (type >= I8 && type <= U64) return width(type) / 8;
    if (type == F32) return 4;
    if (type == F64) return 8;
    return SLOT_SIZE;
}

static inline Type element(Type t) {
    if ((t & LIST) && (t & LIST_LEVELS)) return t - LIST_LEVEL;
    if (wide_string(t)) return U16 | (t & TAINT);
    return string(t) ? U8 | (t & TAINT) : t & ~LIST;
}

static inline bool stream_type(Type type) {
    Type item = element(type);
    return (type & LIST) && (floating(item) || (integer(item) && width(item) >= 32));
}

static inline uint64_t maximum(Type t) {
    return UINT64_MAX >> (64 - width(t) + !unsigned_type(t));
}

static inline uint64_t negative_limit(Type t) {
    return unsigned_type(t) ? 0 : maximum(t) + 1;
}

static inline size_t scalar_width(const unsigned char *p, size_t length) {
    if (!length) return 0;
    if (*p < 128) return 1;
    if (*p < 194 || *p > 244) return 0;
    size_t n = *p < 224 ? 2 : *p < 240 ? 3 : 4;
    if (length < n) return 0;
    for (size_t i = 1; i < n; ++i) {
        if ((p[i] & 192) != 128) return 0;
    }
    if ((*p == 224 && p[1] < 160) || (*p == 237 && p[1] >= 160) ||
        (*p == 240 && p[1] < 144) || (*p == 244 && p[1] >= 144)) return 0;
    return n;
}

#endif
