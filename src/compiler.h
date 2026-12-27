#ifndef QS_COMPILER_H
#define QS_COMPILER_H

#include "types.h"
#include "outcome_text_origin.h"
#include "outcome_layout.h"
#include "digest.h"
#include <stdio.h>
#include <string.h>

enum {
    MAX_DEPTH = 128, MAX_ARGS = 64, MAX_SLOTS = (MAX_STACK - FRAME_HEADER - FRAME_RESERVE) / SLOT_SIZE,
    MAX_FILES = 128, MAX_UNROLL = 1024,
    MAX_SOURCE = 32 << 20, MAX_TOKENS = 2000000, MAX_INSTANCES = 262144,
    DEFAULT_PROOF_BUDGET = 10000, DEFAULT_WRITTEN_BUDGET = 10000000, MAX_PROOF_BUDGET = 1000000
};

typedef struct {
    char *path;
    char *bytes;
    size_t length;
    struct Notebook *book;
} Source;

typedef enum {
    END, NAME, NUMBER, REAL, STRING, CHARACTER, SYMBOL, PART, HOLE, TAIL
} TokenKind;

typedef struct {
    Source *source;
    char *text;
    unsigned start, end, line, column;
    uint32_t length;
    uint8_t kind;
    bool newline;
    bool type_use : 1, record_use : 1;
    bool file_local;
} Token;

_Static_assert(sizeof(Token) <= 40, "source tokens should fit within 40 bytes");

static inline bool private_name(const Token *declaration) {
    return declaration->file_local || *declaration->text == '_';
}

typedef struct {
    Token *data;
    size_t count, capacity;
} Tokens;

typedef enum {
    LITERAL, IDENT, UNARY, BINARY, CHAIN, CALL, METHOD, INDEX, SLICE,
    CONDITIONAL, COALESCE, ARRAY, INTERPOLATE, CAST, RANGE, COMPREHENSION,
    BLOCK, ASSIGN, UPDATE, IF, FOR, WHILE, EACH, BREAK, CONTINUE, RETURN,
    ASSERT, EVAL, MATCH, ARM, ARGUMENT, CLAUSE, QUANTIFIER, TUPLE, FIELD, MEASURE, DESTRUCT,
    COMPTIME, CPU_DISPATCH, PRECHECK, RELEASE, TABLE_LITERAL, ISEL, SELECTION_BLOCK, ENCODING_BLOCK,
    SPREAD, OBJECTIVE, GOTO, GOTO_LABEL, BECOME, HOIST, UNSWITCH, APPLY, THREAD_SCOPE, TRANSACTION_BODY,
    PARALLEL_LOOP, SPAWN, AWAIT, ATOMIC_DECL, ADDRESS_OF, DEREFERENCE, NEW_NODE, PROPERTY, ASSUME, EVENT, NOTE, PIN_CASE, LAMBDA,
    GENERATOR, FOR_CLAUSE, PERFORM
} Kind;

enum { BUILD_LIST, BUILD_DICT, BUILD_SET, BUILD_FLAT_DICT, BUILD_FLAT_SET };

typedef struct Node Node;
typedef struct Function Function;
typedef struct Module Module;
typedef struct Instance Instance;
typedef struct Instruction Instruction;
typedef struct OutcomeUse OutcomeUse;
typedef struct Obligation Obligation;
typedef struct Label Label;
typedef struct Record Record;
typedef struct Dispatch Dispatch;
typedef struct Destroyer Destroyer;
typedef struct Resource Resource;
typedef struct Graph Graph;
typedef struct Check Check;
typedef struct Context Context;
typedef struct Contexts Contexts;
typedef struct Scope Scope;
typedef struct Constraint Constraint;
typedef struct ContextUse ContextUse;
typedef struct Unhandled Unhandled;
typedef struct Pool Pool;
typedef struct Encoder Encoder;
typedef struct Cache Cache;
typedef struct Dependency Dependency;
typedef struct Incremental Incremental;
typedef struct Syntax Syntax;
typedef struct Reuse Reuse;
typedef struct Notice Notice;

struct Notice {
    Token *where;
    char *message;
    Notice *next;
};

enum { TEXT_READ, TEXT_WRITE, TEXT_GROW, TEXT_FORWARD };

struct Node {
    Kind kind;
    union {
        uint8_t alignment;
        uint8_t text_access;
    };
    union {
        int8_t preference;
        int8_t interleave;
        uint8_t row_layout;
    };
    uint16_t unroll;
    Token *token;
    Node *a, *b, *c, *d, *next, *bound, *invariants;
    Token *name;
    Type type;
    union {
        int mode;
        int peel;
    };
};

enum { FIXED_PARAMETER, TYPED_REST, POSITIONAL_REST, KEYWORD_REST };

typedef struct {
    Token *name;
    Type type;
    uint32_t shape;
    Node *value;
    bool copy, captured, reference;
    uint8_t text_access, rest, atomic;
} Param;

typedef struct {
    Token *name;
    Type type;
    int32_t offset : 22;
    uint32_t inverse : 8, merged : 1, separate : 1;
    uint64_t tag;
    uint32_t shape;
    uint32_t byte_offset;
    Module *scope;
    struct Node *initial;
} Field;

typedef struct LinkPair {
    Token *left, *right;
    Record *peer;
    struct LinkPair *next;
    NodeLayout *owned;
} LinkPair;

typedef struct TypeFunction {
    Token *name, *params, *body, *end;
    struct TypeFunction *next;
} TypeFunction;

typedef struct RefinementScope {
    unsigned count;
    Token **names;
    Node **values;
    Type *types;
} RefinementScope;

typedef struct HandlerArm {
    Token *operation;
    Function *function;
    struct HandlerArm *next;
} HandlerArm;

struct Record {
    Token *name;
    Module *module;
    HandlerArm *arms;
    struct Function *generator, *helpers;
    struct AtomicCell **handler_state, **continuation_cells;
    Type *state_lists;
    struct Quantity *quantity;
    struct RecordApplication *application;
    Type type, *flat, tag_type;
    uint32_t *inline_sizes;
    struct OutcomeTextLayout *outcome_text;
    struct OutcomePhysicalLayout *outcome_physical;
    const char *outcome_row_layout; /* shared, statically proved row packet layout */
    struct BorrowField *borrows;
    LinkPair *links;
    struct PoolLayout *pool;
    unsigned borrow_count;
    Field *fields;
    int count, slots, height;
    size_t bytes, alignment, payload_size, payload_alignment;
    unsigned tag_bits, inner_bits;
    bool tuple, open_tuple, active, defined, packed, fixed_tag, reorder;
    bool dynamic, inherited, dataclass, plain, constrained, invariants_checked, has_subclass;
    uint8_t row_layout;
    Record *base, *view, *view_of;
    struct RowShape *row_shapes;
    Function *properties, *constructor, *callable;
    struct CallableEntry *entries;
    Context *callable_context;
    Node *invariants, *refinement;
    RefinementScope *refinement_scope;
    Token *self;
    unsigned method_count;
    bool transferable, view_capture, distinct;
    Instance *worker;
    struct TaskHandle *task;
    bool scoped_worker;
    Destroyer *destroyers;
    Function *failure;
    struct Capability *capability;
    struct Implementation *implements;
    struct TypeRule *interface;
    Record *next;
};

struct Destroyer {
    Token *name;
    bool failure;
    Function *function;
    Destroyer *next;
};

struct Resource {
    Token *name;
    Record *record;
    int slot, flag;
    unsigned diagnostic_offset, diagnostic_stride;
    bool destroyer_input;
    Instance *cleanup, *dead_cleanup;
    Resource *next;
};

typedef enum { NORMAL_CALL, INLINE_CALL, NOINLINE_CALL } CallStyle;
typedef enum { ORDINARY_CODE, HOT_CODE, COLD_CODE } CodePlacement;

struct Function {
    Token *name;
    Token **result_names;
    Token *start, *end;
    Instance *specializations;
    Syntax *syntax;
    unsigned ordinal, parallel_count;
    Module *module;
    Record *receiver;
    struct Member *member;
    Param *params;
    int count, captures;
    Type result;
    unsigned outcomes, reason_mask;
    OutcomeRow outcome_row;
    bool test, implicit, explicit_locals, transaction, cpu_regions, all_variants, single_thread, waitfree, lemma;
    uint8_t inlining, result_access, rest, keywords, placement;
    bool optimize_size, host_fp, addresses, captures_resolved, moves_captures, yields, driven, yield_typed, abortive, drops, inlined, keeps, pauses, performs, inferred_params, low_started;
    uint64_t task_params;
    unsigned capture_reserve;
    Function *resumable, *step, *helper_next, *helper_of;
    Token *continuation;
    struct Record *handler_owner;
    unsigned started, keeping;
    struct Record *frame, *frame_value;
    Type yield_type;
    short item_at, item_cells;
    struct Binding *abort_bindings[8];
    Token *abort_operations[8];
    bool principal_summary_visiting, principal_summary_tried;
    struct SectionSlot *section;
    Token *example;
    Token *heap, *stack, *recursion;
    unsigned heap_limit, stack_limit, depth_limit, kept_cells;
    bool heap_static;
    Constraint *constraint;
    struct Scheme *scheme;
    struct ParallelLoop *parallel;
    struct TrialSettings *trial;
    Node *body, *contracts, *targets;
    Function *owner;
    Record *value_type;
    struct PrincipalSummary *principal_summary;
    Function *next;
};

typedef struct Import {
    Token *alias;
    Token *standard;
    Module *module;
    unsigned index;
    bool qualified, used;
    struct Import *next;
} Import;

typedef struct AtomicCell {
    Token *name;
    Node *value;
    Type type;
    unsigned offset;
    uint64_t initial;
    bool used, retained;
    unsigned model_slot;
    struct AtomicCell *next;
} AtomicCell;

typedef enum {
    ATOM_LOAD, ATOM_STORE, ATOM_ADD, ATOM_SUB, ATOM_FETCH_ADD, ATOM_FETCH_SUB, ATOM_SWAP, ATOM_CAS
} AtomicAction;

enum { ATOMIC_INDIRECT = 1u << 24 };

typedef enum { SEQUENTIAL, RELAXED, ACQUIRE_ORDER, RELEASE_ORDER, ACQUIRE_RELEASE } AtomicOrder;

struct Module {
    Source source;
    struct UnitDeclarations *units;
    AtomicCell *atomics, **atomic_names;
    size_t atomic_count;
    Digest fingerprint;
    Hash *path_prefix;
    Tokens tokens;
    Function **names;
    size_t name_count, name_capacity;
    struct TypeRules *type_rules;
    struct TypeFunction *type_functions;
    Record *records;
    Function *functions, *lemmas, *lambdas;
    Scope *defaults;
    Import *imports;
    unsigned import_count;
    Module *next;
    bool loading, dependency;
};

typedef struct {
    Instance **entries;
    unsigned count, capacity, diagnostic_stride, diagnostic_offset;
    bool active, closes_normally, *needed;
} ThreadGroup;

struct Dispatch {
    Function *contract;
    Record *base;
    Context *context;
    unsigned index, profile;
    Label *adapter;
    size_t count;
    Instance **targets;
    Record **receivers;
    OutcomeRow *physical_outcomes; /* shared native wire row, not a logical effect row */
    unsigned diagnostic_stride;
    bool cpu_outcome_packet;
    Dispatch *next;
};

typedef enum {
    CONSTANT, TEXT, COPY, DROP, CONVERT, MATH, COMPARE, CONCAT, FORMAT, TEXT_EXTEND, TEXT_REPEAT,
    TEXT_JOIN, TEXT_FORMAT, TEXT16, TRANSCODE,
    PRINT, DISPLAY, NEW_LIST, APPEND, GET, PREFETCH, SET, VIEW, LENGTH, REVERSE, SORT, POP, IF_REASON,
    FIND, CLONE, FAIL, CATCH, INVOKE, JUMP, IF_FALSE, IF_TRUE, IF_TAG, IF_COMPARE, INTRINSIC, POWER_MOD,
    FINISH, PROPAGATE, LABEL, STRING_OP, COUNT, EXTEND, INPUT, INPUT_INT, INSERT, REMOVE,
    REDUCE, SUBSTRING, PARSE_INT, RANDOM_VALUE, ENTER_SCOPE, EXIT_SCOPE, CHARGE_WORK,
    DB_NEW, DB_BEGIN, DB_COMMIT, DB_READ, DB_WRITE, DB_ONLY, DB_RESTRICT,
    DB_PROTECT, DB_CAP, DB_OPEN,
    ITER_BEGIN, ITER_END, ITER_LOAD, ITER_NEXT, CHECK_SCOPE, CPU_VALUE, CPU_HERE, IF_CPU,
    VECTOR_BUILD, VECTOR_SPLAT, VECTOR_MATH, VECTOR_COMPARE, VECTOR_SELECT,
    VECTOR_REDUCE, VECTOR_SQRT, VECTOR_FMA,
    PIN, UNPIN, CHECK_INDEX, STACK_ARGS, ARRAY_STORAGE,
    TABLE_NEW, TABLE_PUT, TABLE_GET, TABLE_REMOVE, TABLE_CLEAR, TABLE_STEP, TABLE_READ,
    TABLE_REPLACE, TABLE_COLLECT, TABLE_UPDATE, TABLE_COMBINE, TABLE_EQUAL,
    THREAD_AVAILABLE, THREAD_START, THREAD_JOIN, GROUP_ENTER, GROUP_ADD, GROUP_EXIT,
    SCHED_OPEN, SCHED_CLOSE, TASK_SPAWN, TASK_AWAIT, ATOMIC_ADDRESS, ATOMIC_OP,
    OPEN_NODES, CLOSE_NODES, NODE_NEW, NODE_LOAD, NODE_STORE, NODE_LINK, NODE_FREE, POOL_NEW, ARENA_RESET,
    NODE_READ_VALUE, NODE_WRITE_VALUE,
    POINTER_ADDRESS, POINTER_OFFSET, POINTER_LOAD, POINTER_STORE,
    POINTER_VIEW, POINTER_GET, POINTER_SET, POINTER_EQUAL,
    PAR_FOR, PAR_STORE, PAR_UNIQUE, COV_MATCH, COV_SAMPLE, TRIAL, TIME_SLOT, UNIT_SCALE, BORROW_VIEW, OPEN_VIEW, VIEW_LIST, VIEW_AT,
    ROW_NEW, ROW_CLEAR, ROW_CLONE, ROW_ORDER, ROW_GET, ROW_SET, ROW_APPEND, ROW_EXTEND,
    ROW_INSERT, ROW_REMOVE, ROW_REVERSE, ROW_SORT,
    ACQUIRE, CONSUME, KEEP_ALIVE,
    READ_BINDING, WRITE_BINDING, MUTATE_BINDING, MOVE_BINDING, END_BINDING,
    SAVE_DUTIES, UNWIND_DUTIES, PROOF_SITE, PROOF_OLD, TAIL_DEPTH
} Opcode;

#define END_PRINT (UINT64_C(1) << 32)
#define MATCH_ARM_SITE (UINT64_C(1) << 32)
#define MATCH_SUCCESS_SITE (UINT64_C(1) << 33)
#define INDEXED_USE (UINT64_C(1) << 63)
#define RESTRICT_USE (UINT64_C(1) << 62)
#define PAYLOAD_USE (UINT64_C(1) << 61)
#define LINK_USE (UINT64_C(1) << 60)
#define LINK_GUARD (UINT64_C(1) << 59)
#define LINK_HEAD (UINT64_C(1) << 58)

enum { CHECK_START, CHECK_OPTION, CHECK_BODY, CHECK_END, CHECK_HOLD };
enum { BOTH_PATHS, ONLY_JUMP, ONLY_NEXT };

struct Label {
    /* Frontend-only: an abortive operation catches NONE and relays other outcomes. */
    Label *failure_relay;
    size_t position;
    int block;
    bool bound : 1, detached : 1, resume : 1, counted : 1, interleave : 1, incoming : 1, hoist : 1, bounded_loop : 1;
    uint8_t alignment;
    uint16_t unroll, peel, first_slot, past_slot, switch_slot;
};

static inline bool branch_label(const Label *label) {
    return label->incoming || label->detached || label->resume;
}

static inline bool expand_loop(const Label *label) {
    return label->unroll > 1 || label->peel || label->interleave || label->switch_slot;
}

static inline bool loop_directive(const Label *label) {
    return label->alignment || label->unroll || label->peel || label->switch_slot || label->hoist;
}

enum { TAIL_NONE, TAIL_LOOP, TAIL_CALL, TAIL_RESULT };
enum { SLICE_LEGACY, SLICE_BORROW, SLICE_COPY };
enum { NESTED_EXTENSION_NONE, NESTED_EXTENSION_CELL };

struct OutcomeUse {
    Instruction *op;
    OutcomeRow handled, before_untyped, parent_patterns, parent_cases, arrived;
    unsigned base_handled, untyped;
    Token *binding;
    OutcomeUse *next;
};

typedef struct PausedRegion {
    Function *function;
    unsigned entry_handled, escaping;
    uint8_t parent;
} PausedRegion;

struct Instruction {
    Opcode op;
    uint16_t pins;
    uint8_t profile;
    bool inactive;
    Token *token;
    int dst, a, b, c;
    uint64_t imm;
    union {
        uint64_t divisor, spreads, variant_mask;
        char *text;
        NodeLayout *node_layout;
        struct RangeFact *call_ranges;
        Obligation *obligation;
        struct LeanCondition *lean_condition;
        struct CoverageRequirement *requirement;
        struct Projection *projection;
        struct TrialSite *trial;
        struct Catalog *catalog;
    };
    Label *target;
    Instance *callee;
    Dispatch *dispatch;
    union {
        Record *receiver;
        uint8_t *actual_access;
        ThreadGroup *group;
        char *pack_layout;
        Instruction *paired_branch;
        AtomicCell *cell;
    };
    // Coverage aliases must not overwrite a call's receiver or other
    // operation-specific metadata in the shared union above.
    Instruction *test_origin;
    Record *contract;
    Resource *resource;
    unsigned handled, reasons, required, discharged;
    bool native : 1, discarded : 1, loaded_branch : 1, guard : 1, writes_receiver : 1;
    uint8_t encoding : 3;
    bool narrow : 1, owned_text_elements : 1, native_cell : 1, cell_read_alias : 1, owned_element_read : 1, tuple_stage : 1, native_stream_owner : 1, persistent_owner_copy : 1;
    uint8_t direction : 2, tail : 2, split_result : 1, fixed_condition : 1, test_copy : 1, trial_guard : 1;
    uint8_t form, cell_type, slice_plan, row_slice_plan;
    uint8_t proven_sum_count; // exact small scalar span count plus one; zero means unknown
    uint8_t nested_extension_plan; // compile-time short-lived child-cell loan
    uint16_t parallel_owner_slot; // source owner of a proved single-chunk writable borrow
    uint16_t outcome_variant; // physical alternative within the same nominal outcome (zero for uniform layout)
    uint8_t paused_region;
    uint64_t outcome_local_loans; // compile-time borrowed fields of a locally caught FAIL
    bool native_static_reason; /* closed immortal diagnostic header */
    bool native_text_last_use; /* nonadjacent native ownership move after sole-use proof */
    bool native_join_deferred_move; /* original last-use move if a proposed join loan cannot be selected */
    bool native_outcome_list_owner, native_outcome_row_slice, native_empty_row_copy;
    uint8_t native_header_slice_source, native_header_slice_result;
    bool native_owner_move, native_product_forward, native_slice_result, native_slice_call_source, native_slice_argument_copy, native_fixed_owner, native_lazy_fixed, native_thread_whole_span;
    union {
        int region_boundary;
        unsigned scratch;
        unsigned cursor_bytes;
    };
    uint32_t cell_extent;
    Instruction *next;
};

/* Checked IR is cached independently of the caller-selected storage
 * representation. Keep the original fallible edge for native layout
 * discharges outside the emitted instruction's executable state. */
typedef struct LayoutDischarge {
    struct LayoutDischarge *next;
    Instruction *instruction;
    Label *target;
    unsigned reasons;
} LayoutDischarge;

static inline bool pending_format(const Instruction *op) {
    return op->op == TEXT_FORMAT && !(op->imm >> 16) && op->scratch;
}

static inline bool probes_table(Opcode code) {
    return code == TABLE_GET || code == TABLE_PUT || code == TABLE_REMOVE ||
           code == TABLE_COMBINE || code == TABLE_UPDATE || code == TABLE_EQUAL;
}

static inline bool list_update(Opcode code) {
    switch (code) {
    case APPEND: case EXTEND: case NEW_LIST: case SET: case INSERT:
    case REVERSE: case SORT: case POP: case REMOVE:
        return true;
    default: return false;
    }
}

static inline unsigned path_indices(const Instruction *op) {
    return op->c && list_update(op->op) ? (unsigned)(op->imm >> 32) & 255 : 0;
}

static inline bool duty_checkpoint(const Instruction *op) {
    return op->op == SAVE_DUTIES || op->op == UNWIND_DUTIES;
}

static inline Type typed_outcome_payload(const Instruction *op) {
    return (op->op == FAIL || op->op == CATCH || op->op == IF_REASON) ? (Type)(op->imm >> 32) : UNKNOWN;
}

static inline unsigned typed_outcome_family(const Instruction *op) {
    if (op->op == FAIL) return (uint32_t)op->imm == P_CUSTOM ? PANIC : ERROR;
    return (uint32_t)op->imm;
}

static inline unsigned typed_outcome_marker(unsigned family) {
    return 1u << (family == PANIC ? P_CUSTOM : E_CUSTOM);
}

static inline bool valid_failure_output(const Instruction *op, int arguments) {
    return op->op != FAIL || !op->dst || (op->dst > arguments && op->imm == R_ABSENT &&
           op->reasons == ABSENT_MASK && !op->a && !op->b && !op->c);
}

static inline bool valid_list_path(const Instruction *op, int slots) {
    if (!list_update(op->op)) return true;
    if (!op->c) return !(op->imm >> 32);
    unsigned levels = path_indices(op);
    if (!levels || !(op->imm & LIST) || levels + list_depth(op->imm) > MAX_LIST_DEPTH) return false;
    if (!op->dst || op->c < 1 || op->c > slots - (int)levels || (op->imm >> (40 + levels))) return false;
    return (op->op != POP && op->op != REMOVE) || op->a;
}

static inline int packed_mutation_list(Instruction *op) {
    Type type = instruction_type(op->imm);
    if (!(type & LIST) || element_bytes(element(type)) == SLOT_SIZE || op->c || op->contract) return 0;
    if (op->op == POP || op->op == REMOVE) return op->a;
    if (op->op == INSERT || op->op == REVERSE || op->op == SORT) return op->dst;
    return 0;
}

static inline bool packed_extension(Instruction *op) {
    Type type = instruction_type(op->imm);
    return op->op == EXTEND && (type & LIST) && element_bytes(element(type)) < SLOT_SIZE &&
           op->a && op->dst && !op->b && !op->c && !op->contract;
}

static inline bool packed_comparison(Instruction *op) {
    Type type = instruction_type(op->imm);
    return op->op == COMPARE && ((op->imm >> 8) & 255) != CONTAINS && (type & LIST) &&
           element_bytes(element(type)) < SLOT_SIZE && op->a && op->b && !op->c;
}

static inline int header_search_list(Instruction *op) {
    Type type = instruction_type(op->imm);
    if (!(type & LIST) || !string(element(type)) || text_view_type(element(type)) ||
        !op->a || !op->b || op->c) return 0;
    if (op->op == FIND || op->op == COUNT) return op->a;
    if (op->op == COMPARE && ((op->imm >> 8) & 255) == CONTAINS) return op->b;
    return 0;
}

static inline int packed_search_list(Instruction *op) {
    Type type = instruction_type(op->imm);
    if (!(type & LIST) || element_bytes(element(type)) == SLOT_SIZE || !op->a || !op->b || op->c) return 0;
    if (op->op == FIND || op->op == COUNT) return op->a;
    if (op->op == COMPARE && ((op->imm >> 8) & 255) == CONTAINS) return op->b;
    return 0;
}

static inline int packed_search_needle(Instruction *op) {
    return op->op == COMPARE ? op->a : op->b;
}

typedef enum {
    NO_TEXT_KERNEL, TEXT_FIND, TEXT_COUNT, TEXT_CONTAINS, TEXT_COMPARE, TEXT_AFFIX,
    TEXT_SPLIT, TEXT_REPLACE, TEXT_VALIDATE
} TextKernel;

static inline TextKernel text_kernel(Instruction *op) {
    Type low = op->imm & 255;
    switch (op->op) {
    case FIND: return byte_string(low) ? TEXT_FIND : NO_TEXT_KERNEL;
    case COUNT: return byte_string(low) ? TEXT_COUNT : NO_TEXT_KERNEL;
    case SUBSTRING: return op->imm & WIDE_TEXT ? NO_TEXT_KERNEL : TEXT_CONTAINS;
    case COMPARE:
        if (byte_string(low) && ((op->imm >> 8) & 255) != CONTAINS) return TEXT_COMPARE;
        break;
    case STRING_OP:
        if (wide_string(op->imm >> 8)) return NO_TEXT_KERNEL;
        switch (low) {
        case STARTS: case ENDS: return TEXT_AFFIX;
        case SPLIT: return TEXT_SPLIT;
        case REPLACE: return TEXT_REPLACE;
        case VALIDATE: return TEXT_VALIDATE;
        }
        break;
    default: break;
    }
    return NO_TEXT_KERNEL;
}

/* The byte-kernel classification also drives byte-specific range and SIMD
   optimizations. Keep wide fixed-width native kernels distinct. */
static inline TextKernel wide_text_kernel(Instruction *op) {
    Type low = op->imm & 255;
    switch (op->op) {
    case FIND: return wide_string(low) ? TEXT_FIND : NO_TEXT_KERNEL;
    case COUNT: return wide_string(low) ? TEXT_COUNT : NO_TEXT_KERNEL;
    case SUBSTRING: return op->imm & WIDE_TEXT ? TEXT_CONTAINS : NO_TEXT_KERNEL;
    case COMPARE:
        if (wide_string(low) && ((op->imm >> 8) & 255) != CONTAINS) return TEXT_COMPARE;
        break;
    case STRING_OP:
        if (wide_string(op->imm >> 8) && (low == STARTS || low == ENDS)) return TEXT_AFFIX;
        break;
    default: break;
    }
    return NO_TEXT_KERNEL;
}

enum { TEXT_HOME_VALUE, TEXT_HOME_LITERAL, TEXT_HOME_OWNED, TEXT_HOME_STATIC, TEXT_HOME_SPAN, TEXT_HOME_SLICE, TEXT_HOME_BORROWED_HEADER };
enum { HEADER_PATTERN_BASE = 8 }; /* compiler-only header outcome mode */
enum { REASON_SPANS_NONE, REASON_SPANS_CODES, REASON_SPANS_HEADERS, REASON_SPANS_NATIVE_HEADERS };
#include "table_result_mode.h"

typedef struct {
    unsigned offset : 27, unique_owner : 1, header_list_home : 1, header_list_static : 1, header_list_alias : 1, nested_list_home : 1;
    uint8_t reg;
    uint8_t length_reg : 4, raw_handle : 1, list_home : 1, slice_home : 1, view_list_home : 1;
    uint8_t vector_reg : 4, borrowed_list : 1, text_home : 3;
    bool narrow : 1, packed : 1, vector : 1, inherited_layout : 1, memory_operand : 1, zero_offset : 1, text_wide : 1, fixed_array : 1;
    union {
        uint64_t immediate;
        struct { bool view_list_borrowed_source, view_list_unique, view_list_alias; };
        struct { uint32_t slice_width; uint32_t fixed_count; };
        struct { Type table_kind; uint32_t table_anchor; };
        struct { uint32_t header_literal; uint32_t header_alias_anchor; }; // compiler-only, one plus fixed literal position
        Instruction *literal, *fixed_origin;
        const char *row_layout;
        const struct RowBorrow *row_borrow;
        struct {
            int base;
            unsigned displacement;
        } address;
    };
} Storage;

_Static_assert(MAX_STACK < (1u << 27), "native frame offsets fit compiler storage metadata");

/* Tables and packed scalar sequences share the two-word statically unique
 * home, but their payload layouts and operations are distinct. The type
 * exists only in compiler storage metadata. */
static inline bool native_outcome_scalar_list(Type type) {
    if (!(type & LIST)) return false;
    Type item = element(type);
    return integer(item) || floating(item) || unqualified(item) == BOOL;
}

static inline bool nested_scalar_list_type(Type type) {
    Type leaf = list_leaf(type);
    return list_depth(type) == 2 && !pointer_type(type) && !table_type(type) &&
           (integer(leaf) || floating(leaf) || unqualified(leaf) == BOOL);
}

static inline bool native_header_list_type(Type type) {
    return list_depth(type) == 1 && !pointer_type(type) && !table_type(type) && string(element(type)) && !text_view_type(element(type));
}

static inline bool nested_header_list_type(Type type) {
    Type leaf=list_leaf(type);
    return list_depth(type)==2 && !pointer_type(type) && !table_type(type) &&
        string(leaf) && !text_view_type(leaf);
}

bool native_outcome_row_list(Type type);

static inline bool native_outcome_list_payload(Type type) {
    return native_outcome_scalar_list(type) || nested_scalar_list_type(type) || nested_header_list_type(type) ||
        native_header_list_type(type) || native_outcome_row_list(type);
}

/* A scalar mutation of a depth-two list is a direct operation on
 * the child cell, not a generic managed list-path projection. */
static inline bool nested_scalar_path(const Instruction *op) {
    return path_indices(op) == 1 && !op->contract && !op->resource &&
           native_outcome_scalar_list(instruction_type(op->imm)) &&
           op->dst && op->a &&
           ((op->op == SET && op->b) || ((op->op == APPEND || op->op == EXTEND) && !op->b));
}

static inline int nested_list_store_operand(Instruction *op) {
    if (!nested_scalar_list_type(instruction_type(op->imm)) || op->c || path_indices(op)) return 0;
    if (op->op == APPEND && !op->b) return op->a;
    if (op->op == SET && op->b) return op->a;
    if (op->op == INSERT && op->a) return op->b;
    return 0;
}

static inline Type native_nested_list_home(Storage slot) {
    return slot.nested_list_home ? slot.table_kind : UNKNOWN;
}

static inline bool static_header_list_alias(Storage slot) {
    return slot.header_list_home && slot.header_list_static && slot.header_list_alias && slot.table_anchor;
}

/* A compile-time home bit in a position unused by a normalized table
 * type. It selects the unique text destructor for owners and nullable
 * text read kernels for borrowed homes. It is never stored at runtime. */
enum { NATIVE_TABLE_OWNED_TEXT = TABLE_FIXED };

static inline Type native_table_home(Storage slot) {
    return slot.list_home && (slot.unique_owner || slot.borrowed_list) && slot.packed && table_type(slot.table_kind) ?
        (slot.table_kind & ~NATIVE_TABLE_OWNED_TEXT) : UNKNOWN;
}

static inline bool native_table_owns_text(Storage slot) {
    return native_table_home(slot) && (slot.table_kind & NATIVE_TABLE_OWNED_TEXT);
}

static inline bool native_table_owned_keys(Storage slot) {
    return native_table_owns_text(slot) && native_text_key_table_type(native_table_home(slot));
}

static inline bool native_table_owned_items(Storage slot) {
    return native_table_owns_text(slot) && native_text_item_table_type(native_table_home(slot));
}

static inline int native_table_slot(const Instruction *op) {
    switch (op->op) {
    case TABLE_NEW: case TABLE_PUT: case TABLE_CLEAR: case TABLE_REPLACE:
    case TABLE_UPDATE: case TABLE_COMBINE: case CLONE: return op->dst;
    case TABLE_GET: case TABLE_REMOVE: case TABLE_STEP: case TABLE_READ:
    case TABLE_EQUAL: case TABLE_COLLECT: case PRINT: return op->a;
    default: return 0;
    }
}

static inline Type native_table_operation(const Storage *storage, const Instruction *op) {
    int slot = native_table_slot(op);
    return slot ? native_table_home(storage[slot]) : UNKNOWN;
}

enum { IMMEDIATE = 16 };

typedef struct {
    Instance *instance;
    Instruction *op;
    Resource *resource;
} Caller;

typedef struct ResultUse {
    Instruction *call;
    uint64_t existing, indexed;
    uint16_t *inputs, *targets;
    struct ResultUse *next;
} ResultUse;

typedef struct {
    Token *name;
    Record *type;
    int first;
} ScalarLocal;

typedef struct {
    ScalarLocal *items;
    unsigned count, capacity;
} ScalarLocals;

typedef struct PointerSummary {
    uint64_t writes, returns;
    struct LinkGraph *links;
    struct Pointer *sources;
    struct Pointer **slots;
    unsigned capacity;
    uint8_t *write_slots;
    bool child_groups;
} PointerSummary;

typedef struct {
    unsigned size;
    uint8_t bits[];
} BorrowLayout;

static inline bool projected_field(const BorrowLayout *layout, unsigned slot) {
    return layout && slot / 8 < layout->size && (layout->bits[slot / 8] & (1u << (slot % 8)));
}

struct Unhandled {
    Token *operation, *site;
    Function *via;
    Unhandled *next;
};

struct Instance {
    Function *function;
    Instance *sibling, *folded, *mock_contract;
    Record *thread_handle, *scoped_thread;
    struct TaskFlow *tasks;
    PointerSummary *pointers;
    const BorrowLayout *borrow_layout;
    Caller *callers;
    unsigned caller_count, ordinal;
    Digest key;
    Reuse *reuse;
    bool restored, reused_code, external_imports, no_calls;
    unsigned char *import_uses;
    struct LocalNotice *locals;
    ScalarLocals *scalar_locals;
    void *query_facts;
    struct Projection *projections;
    Obligation *proofs;
    Encoder *fragment;
    uint64_t inference_ns, checking_ns, encoding_ns;
    Type *args;
    const uint32_t *sizes;
    const Type *callable_types;
    uint8_t *text_access;
    uint64_t text_result_aliases;
    uint64_t table_key_result_loans, table_value_result_loans;
    bool result_text_view;
    Type result, receiver_result, seed_result;
    Type observed_text_result; /* source result preserved across closed scalar observation lowering */
    bool text_observer_caller;
    const char *principal_gap;
    unsigned outcomes, reason_mask;
    OutcomeRow outcome_result, outcome_active;
    OutcomeRow *tail_outcomes; /* shared physical ABI row, not a source effect row */
    OutcomeRow *dispatch_outcomes; /* shared dispatch-call wire row */
    bool cpu_outcome_packet; /* native scalar arguments and success across CPU variants */
    OutcomeUse *outcome_uses;
    unsigned typed_return_mask, legacy_custom_mask;
    unsigned outcome_tag_offset, outcome_payload_offset;
    unsigned diagnostic_offset, diagnostic_target_offset, diagnostic_raw_bytes, diagnostic_stride, diagnostic_scope_stride, diagnostic_result_stride;
    bool outcome_register, outcome_leaf, native_cleanup_entry, native_thread_group, native_cell_pointers, has_scalar_slices, has_row_slices;
    unsigned direct_effects, effects;
    Context *context;
    ContextUse *uses;
    Unhandled *unhandled;
    int slots, arguments, results;
    bool active, recursive, reachable, retained, used, exported, external_variant;
    bool needs_cleanup, preserve_ymm, has_cold, has_handlers, has_precheck, packed_result;
    bool directives, thread_entry, parallel_word_packet, parallel_output_packet, tail_loop, compact_call, typed_arguments, typed_text_borrowed, typed_text_unique_result, typed_list_result, typed_list_unique_result, typed_list_borrowed_result, typed_piece_result, compact_raw_known, compact_raw_safe, accounted_calls, static_stack, typed_register_result, typed_register_span_result, task_word_packet, task_reason_values, task_reason_owned;
    uint16_t tail_slots;
    uint64_t tail_text_cells, tail_list_cells; /* component-wide typed exchange owner cells */
    uint64_t tail_borrow_text_arguments, tail_take_list_arguments;
    bool tail_collection_packet;
    uint8_t reads_cpu, profile, suspension, compact_visit, typed_text_result, typed_table_result, typed_register_arguments;
    uint64_t typed_text_arguments, typed_list_arguments, typed_text_spans, typed_fixed_arguments, typed_table_arguments;
    uint64_t typed_header_arguments, typed_row_arguments;
    uint64_t typed_list_take_arguments; /* static transfer of a private native list home */
    uint64_t typed_text_take_arguments; /* private header owners moved after frame entry */
    uint64_t outcome_text_borrow_arguments; /* caller owners proved live through local catches */
    bool *outcome_call_owned_text_slots;
    uint64_t outcome_list_take_arguments, outcome_scalar_range_arguments; /* statically taken scalar-list failure fields */
    bool outcome_list_result; /* closed native owning scalar-list success with typed failures */
    uint8_t outcome_header_result; /* static, owning or fixed-literal native header success */
    uint8_t *outcome_call_list_slots;
    bool *outcome_list_borrow_slots;
    int *outcome_local_list_anchors, *outcome_list_borrow_anchors;
    uint64_t typed_product_text, typed_product_owned, typed_product_lists; /* disjoint native leaves; owned is a text subset */
    uint64_t immortal_text_arguments; /* compile-time immortal whole-text argument origins */
    bool thread_word_packet, thread_borrow_relay;
    bool typed_plain_packet; /* direct plain-call arguments and native result words */
    bool native_frame_register_result; /* scalar result saved across full resource frames */
    Dispatch *entry_dispatch;
    Resource *resources;
    Storage *storage, *row_plan, *nested_header_plan;
    const char **outcome_row_sources; /* compiler-only source packet row layouts */
    int *whole_text_borrows;
    struct WholeTextLoanPlan *whole_text_plan;
    bool *worker_owned_text_slots, *worker_borrowed_text_slots;
    bool worker_text_return, worker_return_prior_arguments;
    uint8_t *outcome_text_slots, *outcome_list_slots, *outcome_header_slots;
    bool *row_header_borrows, *header_argument_slots;
    bool *immortal_header_list_slots; /* closed source construction and read-only list parameter */
    bool *native_reason_span_slots, *native_unique_text_slots;
    uint16_t *pin_slots;
    unsigned full_slots, whole_slots, unique_whole_slots, static_text_slots, borrowed_span_words, packed_slots, view_list_slots, unique_packed_slots, header_list_slots, nested_list_slots, owned_text_table_slots, frame_bytes, saved, compact_frame, call_stack_bytes;
    Graph *graph;
    ResultUse *result_uses;
    struct StackUse *stack_args;
    bool arrays, repeated_arrays, format_bounds, refresh_receiver;
    struct Escapes *escapes;
    struct RangeAnalysis *ranges;
    Token *allocation, *allocator_mode;
    Instruction *first, *last;
    struct PausedRegion *paused_regions;
    unsigned paused_region_count;
    LayoutDischarge *layout_discharges;
    size_t address, wrapper, stack_bound, fold_work;
    Instance *next;
    struct Lowering *lowered;
};

static inline bool typed_outcome_row(OutcomeRow row) {
    for (size_t j = 0; j < row.count; ++j) if (row.items[j].payload) return true;
    return false;
}

static inline bool native_thread_list_result(const Instance *i) {
    return i->thread_word_packet && i->typed_list_result && i->typed_list_unique_result;
}

static inline bool native_worker_list_result(const Instance *i) {
    return (i->task_word_packet || i->thread_word_packet) &&
           (i->outcome_list_result || i->outcome_header_result || (i->typed_list_result && i->typed_list_unique_result));
}

static inline bool native_thread_owned_result(const Instance *i) {
    return i->typed_text_unique_result || native_thread_list_result(i) || (i->thread_word_packet && i->outcome_header_result);
}

static inline unsigned worker_packet_results(const Instance *i) {
    if (native_worker_list_result(i)) return 2;
    return (i->task_word_packet || i->thread_word_packet) && (i->result == VOID || i->result == NEVER) ? 0 : (unsigned)i->results;
}

static inline bool typed_outcome_return(const Instance *i) {
    return typed_outcome_row(i->outcome_result) || typed_outcome_row(i->function->outcome_row);
}

static inline OutcomeRow outcome_result_row(const Instance *i) {
    return i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
}

static inline unsigned plain_reasons(const Instance *i) {
    return i->reason_mask & ~(i->typed_return_mask & ~i->legacy_custom_mask);
}

static inline bool failures_exceed(const Function *contract, unsigned reasons, OutcomeRow row) {
    OutcomeRow limit = contract->outcome_row;
    for (unsigned family = ERROR; family <= PANIC; family *= 2)
        if (outcome_row_family_count(limit, family) && (reasons & family_mask(family) & ~contract->reason_mask))
            return true;
    for (size_t j = 0; j < row.count; ++j) {
        uint16_t tag;
        OutcomeAlternative item = row.items[j];
        if (item.payload && outcome_row_family_count(limit, item.family) && !outcome_row_tag(limit, item, &tag))
            return true;
    }
    return false;
}

static inline bool task_native_diagnostics(const Instance *i) {
    return typed_outcome_return(i) || i->diagnostic_result_stride || i->diagnostic_scope_stride;
}

static inline bool thread_native_diagnostics(const Instance *i) {
    return i->native_thread_group || task_native_diagnostics(i);
}

static inline bool typed_outcome_body(const Instance *i) {
    return i->outcome_active.count || typed_outcome_return(i) || i->tail_outcomes || i->diagnostic_stride;
}

static inline bool typed_outcome_indirect(const Instance *i) {
    return (typed_outcome_return(i) || i->tail_outcomes) && !i->outcome_register;
}

static inline bool typed_outcome_frame(const Instance *i) {
    return !i->outcome_leaf && (i->outcome_active.count || i->outcome_register);
}

static inline bool typed_text_argument(Instance *i, int index) {
    return i->typed_arguments && (unsigned)index < 64 && (i->typed_text_arguments & (UINT64_C(1) << index));
}

static inline bool typed_text_take_argument(Instance *i, int index) {
    return typed_text_argument(i, index) && (i->typed_text_take_arguments & (UINT64_C(1) << index));
}

static inline bool typed_text_span_argument(Instance *i, int index) {
    return typed_text_argument(i, index) && (i->typed_text_spans & (UINT64_C(1) << index));
}

static inline uint64_t typed_product_result_mask(const Instance *i) {
    return i->typed_product_text | i->typed_product_lists;
}

static inline bool typed_result_packet(const Instance *i) {
    return (i->typed_plain_packet && !i->typed_register_result && !(i->tail_collection_packet && i->typed_text_result)) || typed_product_result_mask(i);
}

static inline uint64_t typed_pair_arguments(Instance *i) {
    return typed_argument_pair_mask(i->typed_list_arguments, i->typed_fixed_arguments | i->typed_list_take_arguments, i->typed_text_spans) | i->typed_header_arguments | i->typed_row_arguments;
}

static inline bool native_thread_span_packet(const Instance *i) {
    return i->thread_word_packet && i->typed_list_arguments;
}

static inline uint64_t thread_launch_pair_arguments(Instance *i) {
    return native_thread_span_packet(i) ? typed_pair_arguments(i) | i->typed_list_take_arguments : 0;
}

static inline size_t thread_packet_words(Instance *i) {
    return typed_argument_packet_word(thread_launch_pair_arguments(i), (size_t)i->arguments);
}

static inline bool typed_header_argument(Instance *i,int index) {
    return i->typed_arguments && (unsigned)index<64 && (i->typed_header_arguments & (UINT64_C(1)<<index));
}

static inline bool typed_row_argument(Instance *i,int index) {
    return i->typed_arguments && (unsigned)index<64 && (i->typed_row_arguments & (UINT64_C(1)<<index));
}

static inline bool typed_owner_pair_argument(Instance *i,int index) {
    return typed_header_argument(i,index) || typed_row_argument(i,index);
}

static inline bool typed_list_argument(Instance *i, int index) {
    return i->typed_arguments && (unsigned)index < 64 &&
           (i->typed_list_arguments & (UINT64_C(1) << index));
}

static inline bool typed_list_take_argument(Instance *i, int index) {
    return typed_list_argument(i, index) && (i->typed_list_take_arguments & (UINT64_C(1) << index));
}

static inline bool table_result_matches(const Instance *i, Storage slot) {
    if (!slot.unique_owner || slot.borrowed_list || native_table_home(slot) != i->result) return false;
    bool text = native_text_key_table_type(i->result) || native_text_item_table_type(i->result);
    if (!text && !plain_scalar_table_type(i->result)) return false;
    return table_result_mode_accepts(i->typed_table_result, text, native_table_owns_text(slot));
}

static inline bool typed_table_argument(const Instance *i, int index) {
    return i->typed_arguments && (unsigned)index < 64 &&
           (i->typed_table_arguments & (UINT64_C(1) << index));
}

/* A table argument borrows the caller's existing home. Local aliases of
 * the argument share its pointer slot, not a new table or owner. */
static inline bool indirect_table_home(const Instance *i, int index) {
    Storage slot = i->storage[index];
    return native_table_home(slot) && slot.borrowed_list &&
        (!slot.table_anchor || (slot.table_anchor <= (unsigned)i->arguments &&
                               typed_table_argument(i, (int)slot.table_anchor - 1)));
}

static inline bool typed_fixed_argument(Instance *i, int index) {
    return typed_list_argument(i, index) && (i->typed_fixed_arguments & (UINT64_C(1) << index));
}

static inline uint32_t borrowed_fixed_count(Storage slot) {
    return slot.borrowed_list && slot.packed && !native_table_home(slot) ? slot.fixed_count : 0;
}

unsigned typed_list_width(Instance *i, int index);
unsigned text_span_parts(Instance *i, Instruction *op);
uint64_t whole_text_self_parts(Instance *i, Instruction *op);

static inline Type transfer_type(Instance *i) {
    return i->receiver_result ? i->receiver_result : i->result;
}

typedef struct InlineUse {
    Instance *callee;
    struct InlineUse *next;
} InlineUse;

typedef struct Lowering {
    Instance body;
    InlineUse *calls;
    unsigned count;
} Lowering;

static inline Instance *native_body(Instance *i) {
    return i->lowered ? &i->lowered->body : i;
}

static inline bool inline_call(Instruction *op) {
    return op->op == INVOKE && op->callee->function->inlining == INLINE_CALL;
}

static inline unsigned frame_size(Instance *i) {
    Instance *body = native_body(i);
    if (body->compact_frame) return body->compact_frame;
    return body->frame_bytes + body->call_stack_bytes + FRAME_HEADER + FRAME_RESERVE + (i->tail_slots ? 16 : 0) +
           (typed_outcome_indirect(i) ? 16 : 0) + (i->diagnostic_result_stride ? 16 : 0);
}

typedef struct {
    size_t headers, instructions, data, startup, helpers, constants, padding, merged, total;
    unsigned features;
    bool direct;
} Footprint;

typedef struct {
    unsigned char *data;
    size_t size, capacity;
} Buffer;

typedef enum { NO_IMAGE, EXECUTABLE, SHARED_LIBRARY, STATIC_ARCHIVE } ArtifactKind;
typedef enum { ARCH_AMD64, ARCH_AARCH64, ARCH_RISCV64 } Architecture;

typedef struct {
    size_t entry, data, bss;
    ArtifactKind kind;
    Architecture arch;
} Artifact;

typedef struct {
    size_t code, data, frame, peak;
    Token *site;
    Instance *child;
    bool tail;
} RiscSize;

typedef struct {
    Module *root, *modules;
    struct UnitSet *units;
    struct PoolLayout *pool_types;
    Footprint footprint;
    Artifact artifact;
    RiscSize *risc;
    struct Listing *listing;
    struct Documentation *documentation;
    struct QueryStore *query_store;
    struct SourceQueue *source_queue;
    struct Coverage *coverage;
    struct TrialOptions *trial_options;
    struct TrialSuite *trials;
    Instance *instances, *main, *lemmas;
    Function *principal_function;
    bool skip_type_seed, explain_type_seed, require_algebraic_result;
    struct InstanceChunk *instance_chunk;
    Dispatch *dispatches, *cpu_dispatches;
    struct CodeSections *sections;
    struct ForeignExport *exports;
    unsigned cpu_tables;
    bool cpu_regions, place_functions, plain_typed_catches;
    uint8_t reason_span_mode;
    Contexts *contexts;
    struct Catalog *catalogs;
    struct TypeCheck *type_checks;
    struct InterfaceSlot *pending_slots;
    struct TypeRule *callable_views;
    struct HeapBound *heap_bounds;
    bool has_context, has_views, has_invariants, has_tasks, has_native_task_outcomes, has_native_diagnostics, has_native_managed_outcomes, has_owned_native_outcomes, has_native_list_outcomes, has_native_row_outcomes, has_native_owned_row_outcomes, has_native_nested_header_outcomes, has_native_recursive_row_outcomes, has_native_nested_outcomes, has_native_header_outcomes, has_native_owned_header_outcomes, has_native_pattern_outcomes, has_failure_destroyers, has_native_cleanup_outcomes;
    bool has_typed_failures; // some err or panic can carry a record
    uint8_t task_word_packets;
    unsigned global_bytes, scalar_input_offset, native_root_stack_extra;
    int module_count, instance_count, analysis_depth, record_depth;
    bool has_models;
    bool testing, examples, notebook_tests, library, warnings_as_errors, explicit_target;
    unsigned warnings, proof_budget, written_budget, cpu, model;
    Architecture arch;
    unsigned jobs;
    bool timings, querying, no_cache, scalar_image, threaded, spawns, native_thread_words, typed_thread_results, reads_input, numa_target, numa, placement;
    Token *allocator_mode;
    bool cache_hit, recording, proof_report, lean_model;
    struct Conformance *conformance;
    Buffer build_record;
    Digest build_record_key;
    const char *compiler_identity;
    Cache *cache;
    Incremental *incremental;
    Dependency *inputs;
    const char *work_root;
    struct WorkScope *scope;
    unsigned parsed_hits, checked_hits, encoded_hits;
    Notice *notices, *last_notice;
    Pool *pool;
    Instance **ordered;
    uint64_t start_ns, parsing_ns, analysis_ns, encoding_ns;
    struct Record *continuation, *continuation_queue;
    Function *started[64], *keeping[64];
    unsigned started_count, keeping_count, continuation_args, start_context_count, resume_count, kept_count;
    struct Node **kept_nodes;
    struct Context *start_contexts[64];
    struct Instance *dispatch;
    Function *low_step, *pending_within[64];
    Token *pending_sites[64];
    unsigned pending_count;
} Program;

static inline bool thread_edge(Instruction *op) {
    return op && (op->op == THREAD_START || op->op == THREAD_JOIN || op->op == PAR_FOR ||
                  op->op == TASK_SPAWN || op->op == TASK_AWAIT);
}

static inline bool joins_workers(Instruction *op) {
    return op && (op->op == THREAD_JOIN || op->op == GROUP_EXIT);
}

static inline bool empty_duty_pair(Instruction *op) {
    Instruction *end = op->next;
    return op->op == ACQUIRE && end && end->op == CONSUME && op->resource &&
           op->resource == end->resource && op->dst == end->dst &&
           op->profile == end->profile && op->inactive == end->inactive &&
           !op->target && !end->target && !op->reasons && !end->reasons && !op->pins && !end->pins;
}

static inline bool worker_boundary(Instruction *op) {
    return op && (op->op == THREAD_START || op->op == PAR_FOR || joins_workers(op));
}

static inline int call_inputs(Instruction *op) {
    if (op->op == PAR_FOR) return op->callee->arguments - (op->dst != 0);
    return op->op == THREAD_JOIN || op->op == TASK_AWAIT ? 1 : op->callee->arguments;
}

static inline size_t parallel_packet_words(Instruction *op) {
    return typed_argument_packet_word(typed_pair_arguments(op->callee), (size_t)call_inputs(op));
}

static inline unsigned parallel_output_words(Instruction *op) {
    return !op->dst ? 0 : (op->imm & LIST) ? 2 : 1;
}

static inline int call_outputs(Instruction *op) {
    if (op->op == PAR_FOR) return op->dst != 0;
    return op->op == THREAD_START || op->op == TASK_SPAWN ? 1 : op->callee->results;
}

static inline unsigned call_reasons(Instruction *op, Instance *callee) {
    if (op && (op->op == THREAD_START || op->op == TASK_SPAWN)) return 0;
    if (joins_workers(op)) return callee->reason_mask & ~PANIC_MASK;
    return callee->reason_mask;
}

static inline bool target_group(Instruction *op) {
    return op->op == GROUP_EXIT || op->op == SCHED_CLOSE || (op->op == TASK_AWAIT && op->group);
}

static inline size_t target_count(Instruction *op) {
    if (target_group(op)) return op->group->count;
    return op->dispatch ? op->dispatch->count : op->callee != NULL;
}

static inline Instance *target_at(Instruction *op, size_t j) {
    if (target_group(op)) return op->group->entries[j];
    return op->dispatch ? op->dispatch->targets[j] : op->callee;
}

void *allocate(size_t size);
void *resize_array(void *data, size_t used, size_t size, size_t next);
void release_all(void);
void reset_compiler(void);
void reset_records(void);
void reset_pauses(void);
void reset_vectors(void);
int compile_command(int argc, char **argv);
void report_error(Token *where, const char *message);
size_t memory_reserved(void);
char *slice(const char *s, size_t n);
char *format(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
_Noreturn void fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
_Noreturn void error(Token *where, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
_Noreturn void unsupported(Token *where, const char *feature);
void warning(Program *program, Token *where, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void append(Buffer *b, const void *bytes, size_t n);
void write_buffer(const char *path, Buffer b, unsigned permissions);
void write_library(const char *path, Buffer b, const char *header, Buffer declarations);
void write_new(const char *path, Buffer b, const char *companion, Buffer metadata);
Source read_source(const char *path);
Tokens lex(Source *source);
static inline bool is(const Token *t, const char *text) {
    return (t->kind == NAME || t->kind == SYMBOL) && *t->text == *text && !strcmp(t->text, text);
}
static inline bool update_token(const Token *t) {
    static const char *const updates[] = {"=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^=",
                                          "++", "--"};
    for (size_t j = 0; j < sizeof(updates) / sizeof(*updates); ++j)
        if (is(t, updates[j])) return true;
    return false;
}
static inline bool assigned_name(const Token *t) {
    if (t->kind != NAME || is(t - 1, ".") || is(t - 1, "->") || is(t - 1, "*") || is(t - 1, "&")) return false;
    return update_token(t + 1);
}
static inline bool field_assigned_name(const Token *t) {
    if (t->kind != NAME || is(t - 1, ".") || is(t - 1, "->") || is(t - 1, "*") || is(t - 1, "&")) return false;
    const Token *at = t + 1;
    if (!is(at, ".")) return false;
    while (is(at, ".") && at[1].kind == NAME) at += 2;
    return update_token(at);
}
Module *parse(Program *program, char *path, Token *site);
Function *resolve(Module *module, Token *name);
Function *lambda_function(Module *module, Token *open);
Function *resolve_public(Module *module, Token *name);
Function *declared_method(Record *receiver, Token *name);
bool math_member(Token *name);
Type type_name(const char *name);
unsigned machine_model(const char *name);
const char *machine_name(unsigned model);
void select_target(Program *program, const char *name);
const char *arch_name(Architecture arch);
const char *platform_name(Architecture arch);
const char *target_label(Program *program);
unsigned target_width(Program *program);
const char *machine_hint(Program *p, uint64_t value);
Type list_type(Token *site, Type item);
bool scalar_payloads(Record *r);
Type checked_pointer(Token *site, Type target, unsigned flags);
Type checked_table(Token *site, Type key, Type item, bool flat);
const char *type_string(Type t);
const char *access_type(Type t, unsigned access);
Record *record(Type type);
Record *vector_record(Type type);
Type vector_name(const char *name);
Record *find_record(Module *module, Token *name);
Record *find_variant(Module *module, Token *name, int *index);
Record *new_record(Module *module, Token *name);
Type pool_type(Program *program, Token *site, Record *node);
Type tuple_type(Token *t, Field *fields, int count);
int value_slots(Type type);
size_t layout_size(Type type, bool alignment);
Type built_in_failure(Module *module, Token *name, unsigned family);
Token *constructed_name(const Node *failure);
Type constructed_failure(Module *module, Token *name, unsigned family);
bool plain_outcome_payload(Type type);
bool native_outcome_payload_supported(Type type);
bool risc_outcome_payload_supported(Type type);
bool managed_outcome_payload(Type type);
unsigned native_outcome_field_offset(Type type, int field);
OutcomePayload native_outcome_payload_layout(Type type);
size_t field_bytes(Field field, bool alignment);
size_t field_order(const Record *r, int *order);
Record *const *record_types(unsigned *count);
size_t target_line(Program *p);
void layout_report(Program *p);
void layout_hints(Program *p);
const char *record_name(Record *r);
bool large_value(Type type);
bool derives(Record *actual, Record *base);
bool outcome_matches(Type pattern, Type payload);
Record *view_root(Record *r);
Function *find_method(Record *r, Token *name);
Type view_type(Record *r);
void prepare_records(Program *program);
void analyze(Program *program);
void prepare_atomics(Program *program);
void layout_atomics(Program *program);
void explore_atomics(Program *program, unsigned schedules);
void infer_table_result_loans(Program *program);
void check_mutating_value_calls(Program *program);
void check_flow(Instance *instance);
void project_lifetimes(Instance *fn);
void restore_paths(Instance *instance);
void check_duties(Instance *fn);
void collect_orphans(Instance *fn);
void defer_orphan(Record *type);
ThreadGroup *task_group(Type type);
bool has_pending_tasks(Instance *i);
void index_callers(Program *program);
void solve_graph(Program *program);
bool discover_native_outcome_variants(Program *program);
unsigned native_outcome_variants(Type nominal);
const uint8_t *native_outcome_variant_modes(Type nominal, unsigned variant);
void select_native_outcome_text_modes(Program *program);
void select_native_outcome_list_homes(Program *program);
void select_native_outcome_list_entries(Program *program);
unsigned native_outcome_text_mode(Type nominal, int slot);
unsigned native_outcome_header_literal(Type nominal, int slot);
const char *native_outcome_nested_header_layout(Type nominal,int slot);
unsigned provisional_outcome_text_mode(Type nominal, unsigned variant, int slot);
bool native_owned_text_source(Instruction *op);
bool native_outcome_list_borrowed(Type nominal, int slot);
bool native_outcome_has_owned_fields(Type nominal);
void assign_storage(Instance *instance, Program *program);
void prepare_reason_spans(Program *program);
bool compact_calls_allowed(Program *program);
void select_compact_calls(Program *program);
void select_typed_arguments(Program *program);
bool projected_cell_candidates(Program *program);
bool native_table_call_candidates(Program *program);
void select_native_table_calls(Program *program);
void select_native_list_take_calls(Program *program);
void select_native_rest_borrow_results(Program *program);
bool native_parallel_output_candidates(Program *program);
void select_native_parallel_outputs(Program *program);
bool native_thread_span_candidates(Program *program);
void select_native_thread_spans(Program *program);
bool native_unique_text_result_candidates(Program *program);
void select_native_unique_text_results(Program *program);
bool native_owned_worker_candidates(Program *program);
bool native_thread_list_result_candidates(Program *program);
void select_native_thread_list_results(Program *program);
void select_native_owned_worker_packets(Program *program);
bool native_unique_list_result_candidates(Program *program);
bool native_piece_result_candidates(Program *program);
void prepare_native_piece_results(Program *program);
void select_native_piece_results(Program *program);
void select_native_unique_list_results(Program *program);
void prepare_native_product_results(Program *program);
void select_native_product_results(Program *program);
void select_native_cells(Program *program);
bool select_expanded_scalar_slices(Program *program, Instance *body);
bool native_scalar_slice_result_candidates(Program *program);
void prepare_native_scalar_slice_results(Program *program);
bool reject_unproved_scalar_slice_results(Program *program);
void select_accounted_frames(Program *program);
void select_static_stack_guards(Program *program);
bool frame_register_candidates(Program *program);
void select_frame_register_results(Program *program);
void select_typed_register_results(Program *program);
void verify_compact_call(Instance *instance);
void prepare_compact_body(Instance *instance);
void bound_compact_calls(Program *program);
void argument_storage(Instance *instance);
void resolve_stack_arguments(Program *program);
void refresh_cpu_reads(Instance *instance);
void inherit_layout(Instance *instance);
int *managed_slots(Instance *instance);
void expand_directives(Program *program);
Instruction *native_order(Instance *instance);
Buffer executable(Program *program);
Buffer risc_executable(Program *program);
Buffer library_code(Program *program, Buffer *machine_slots);
static inline unsigned export_outcomes(const Function *f) {
    return f->outcomes | (f->single_thread ? PANIC : 0);
}

static inline unsigned function_reason_tag(const Function *f, Reason reason) {
    uint16_t tag;
    OutcomeAlternative item = {.builtin = reason, .family = reason < P_COUNT ? PANIC : ERROR};
    if (!outcome_row_tag(f->outcome_row, item, &tag)) fatal("builtin outcome absent from declared row");
    return tag;
}

/* Only the current builtin-only foreign adapters need this compact lookup
 * table. It is derived from the declaration row rather than separately
 * tracked by the parser. */
static inline void function_reason_order(const Function *f, uint8_t order[R_COUNT]) {
    memset(order, 0, R_COUNT);
    unsigned errors = 0, panics = 0;
    for (size_t j = 0; j < f->outcome_row.count; ++j) {
        OutcomeAlternative item = f->outcome_row.items[j];
        unsigned ordinal = item.family == PANIC ? panics++ : errors++;
        if (item.builtin != R_OK) {
            if (ordinal > UINT8_MAX) fatal("builtin adapter cannot encode typed outcome rows");
            order[item.builtin] = (uint8_t)ordinal;
        }
    }
}

static inline unsigned wrong_thread_tag(const Function *f) {
    return outcome_tag_index(PANIC, (unsigned)outcome_row_family_count(f->outcome_row, PANIC));
}

Buffer library_file(Program *program, bool shared);
Buffer library_header(Program *program, const char *output);
size_t foreign_exports(Program *program);
bool scalar_export(Instance *instance);
void scalar_boundary(Encoder *encoder, Instance *instance, bool result);
void foreign_record(Record *record);
Buffer formatted(Source *source);
void print_inference(Program *p, bool inference_all);
void inspect(Program *program);
void native_report(Program *program, Instance *instance);
const char *scalar_description(ScalarLocal *local);
bool plain_result(Type type);
void lower_scalar_fields(Instance *fn);
void native_forms(Program *p);
void upper_report(Program *program, Instance *instance);
const char *native_decision(Program *program, Instruction *op);
void cpu_hints(Program *program);
void hints(Program *program, const char *topic);
void bounds(Program *program);
void stack_report(Program *program);
void stack_analysis(Program *program);
int run(Buffer b);
int sealed_image(Buffer b, bool executable_image);
int run_capture(Buffer b, Buffer *out, size_t limit);

#endif
