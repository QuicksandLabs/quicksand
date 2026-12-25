#ifndef QS_AMD64_H
#define QS_AMD64_H

#include "compiler.h"
#include "native_output.h"

typedef struct Patch {
    size_t offset;
    Label *label;
    Instance *instance;
    size_t data;
    bool helper, short_jump, global, local_address;
    struct Patch *next;
} Patch;

typedef struct Cold {
    Label start, resume;
    Instruction *op;
    Reason reason;
    bool upper_dirty;
    struct Cold *next;
} Cold;

typedef struct NativeCleanupThunk {
    struct NativeCleanupThunk *next;
    Instance *entry;
    unsigned delta, stride, helper;
    Label start;
} NativeCleanupThunk;

typedef struct JumpTable {
    struct JumpTable *next;
    size_t offset, origin;
    unsigned count;
    Label *targets[];
} JumpTable;

typedef enum { FULL_FRAME, LEAF_SPILLS, ACCOUNTED_SPILLS, BORROWED_ARGUMENTS, BORROWED_SPILLS, TYPED_BORROWED_SPILLS } FrameMode;

enum {
    ISA_POPCNT = 1, ISA_LZCNT = 2, ISA_TZCNT = 4, ISA_FMA = 8, ISA_AVX2 = 16, ISA_AVX = 32,
    ISA_AVX512F = 512, ISA_BMI2 = 2048, ISA_AVX512BW = 32768, ISA_AVX512VL = 262144,
    ISA_WIDE = ISA_AVX | ISA_AVX2 | ISA_AVX512F | ISA_AVX512BW | ISA_AVX512VL,
    ISA_ALL = ISA_POPCNT | ISA_LZCNT | ISA_TZCNT | ISA_FMA | ISA_BMI2 | ISA_WIDE
};

struct Encoder {
    Buffer code, data;
    Footprint *footprint;
    size_t data_gap, global_bytes;
    struct Patch *patches;
    JumpTable *jumps;
    struct Table *tables;
    struct RowLiteral *rows;
    struct DiagnosticLiteral *diagnostic_plans;
    NativeCleanupThunk *cleanup_thunks;
    Dispatch *dispatches;
    unsigned cpu, features, alignment, scalar_input_offset;
    bool scalar, upper_dirty, auto_text, reporting, threaded, numa, cleanup, tagged, compact_call, plain_typed_catches, typed_thread_results;
    uint8_t word_tasks, reason_span_mode;
    uint8_t reads_cpu, profile, frame_base, encoding, vl;
    FrameMode frame_mode;
    Label *resolve_cpu;
    Label *leave, *leaf_failure, *status_leave;
    Instance *function;
    struct ScalarSlot *scalar_slots;
    size_t *literal_offsets;
    unsigned outgoing, temporary_stack;
    Cold *cold;
    struct CoverPlan *coverage;
};

enum { AX, CX, DX, BX, SP, BP, SI, DI };

bool scalar_program(Program *p);
FrameMode native_frame(Instance *i);
void scalar_function(Encoder *e, Instance *i);
void scalar_direct_invoke(Encoder *e, Instruction *op);
unsigned scalar_call_stack(Instance *i);
bool whole_join_direct(Instance *i, Instruction *op);
bool typed_argument_direct(Instance *i, Instruction *op);
bool scalar_aggregate_result(Instance *i);
unsigned scalar_memory_result(Instance *i);
void compact_scalar_guard(Encoder *e, unsigned budget);
void compact_scalar_failure(Encoder *e, Token *site, Reason reason);
void compact_scalar_failure_args(Encoder *e, Token *site, Reason reason);
void compact_scalar_tail_failure(Encoder *e);
unsigned scalar_offset(Encoder *e, int slot);
unsigned scalar_real(Encoder *e, int slot, bool single);
void call_instance(Encoder *e, Instance *i);
void jump_instance(Encoder *e, Instance *i);
void scalar_failure(Encoder *e, Token *site, Reason reason);
void scalar_read_helper(Encoder *e);
void scalar_print(Encoder *e, Instruction *op, Instruction *literal, Label *failure);
void load_constant(Encoder *e, unsigned reg, uint64_t value);

#define encode(e, ...) append(&(e)->code, (unsigned char[]){__VA_ARGS__}, sizeof((unsigned char[]){__VA_ARGS__}))

static inline void byte(Encoder *e, unsigned char b) {
    append(&e->code, &b, 1);
}

static inline void word(Encoder *e, uint32_t w) {
    append(&e->code, &w, 4);
}

static inline unsigned frame_operand(Encoder *e, unsigned field) {
    return 0x80 | ((field & 7) << 3) | e->frame_base;
}

static inline void frame_offset(Encoder *e, unsigned offset) {
    if (e->frame_base == SP) byte(e, 0x24);
    word(e, offset);
}

static inline void address_bytes(Encoder *e, unsigned base, unsigned reg, unsigned offset) {
    unsigned mode = !offset ? 0 : offset < 128 ? 0x40 : 0x80;
    byte(e, mode | ((reg & 7) << 3) | base);
    if (base == SP) byte(e, 0x24);
    if (mode == 0x40) byte(e, offset);
    if (mode == 0x80) word(e, offset);
}

static inline void frame_bytes(Encoder *e, unsigned reg, unsigned offset) {
    if ((e->frame_mode == BORROWED_ARGUMENTS || e->frame_mode == BORROWED_SPILLS) &&
        offset < (unsigned)(e->function->arguments + 1) * SLOT_SIZE) {
        if (offset < SLOT_SIZE) fatal("invalid borrowed argument");
        address_bytes(e, BX, reg, offset - SLOT_SIZE);
    } else address_bytes(e, e->frame_base, reg, offset + (e->frame_base == SP ? e->temporary_stack : 0));
}

static inline void frame_access(Encoder *e, unsigned op, unsigned reg, unsigned offset) {
    encode(e, reg >= 8 ? 0x4c : 0x48, op);
    frame_bytes(e, reg, offset);
}

static inline void adjust_frame(Encoder *e, unsigned frame, bool subtract) {
    if (!frame) return;
    unsigned op = subtract ? 0xec : 0xc4;
    if (frame < 128) encode(e, 0x48, 0x83, op, frame);
    else {
        encode(e, 0x48, 0x81, op);
        word(e, frame);
    }
}

void branch(Encoder *e, unsigned condition, Label *target);
void table_address(Encoder *e);
void jump_table(Encoder *e, Instruction *first);
void check_jump_tables(Encoder *e, JumpTable *tables);
void resolve_branches(Encoder *e);
void mark(Encoder *e, Label *l);
unsigned displacement(Encoder *e, int slot);
void load_scalar(Encoder *e, unsigned reg, int slot);
void text_span_words(Encoder *e, int slot, unsigned pointer, unsigned length);
void text_cursor_words(Encoder *e, int slot);
void move_scalar(Encoder *e, unsigned dst, unsigned src, bool narrow);
void store_scalar(Encoder *e, int slot, unsigned reg);
void vector_code(Encoder *e, Instruction *op);
void scalar_bit_count(Encoder *e, unsigned bits);
void print_required_features(unsigned mask);
void machine_op(Encoder *e, Instruction *op);
void machine_set_static_header(Encoder *e, Instruction *op);
void initialize_atomics(Encoder *e, Program *p);
void global_reference(Encoder *e, unsigned offset);

#endif
