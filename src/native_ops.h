#ifndef QS_NATIVE_OPS_H
#define QS_NATIVE_OPS_H

#include "compiler.h"
#include "format_layout.h"

typedef enum {
    BIT_COUNT, LEADING_ZEROS, TRAILING_ZEROS, MULTIPLY_HIGH, SELECT_VALUE,
    SQUARE_ROOT, FUSED_MULTIPLY_ADD, SOFTWARE_MULTIPLY_ADD,
    SCALAR_BIT_COUNT, SCALAR_LEADING_ZEROS, SCALAR_TRAILING_ZEROS,
    ABSOLUTE_VALUE, GREATEST_DIVISOR, INTEGER_SQRT, INTEGER_LOG2, MODULAR_POWER,
    CHECKED_ADD, CHECKED_SUB, CHECKED_MUL,
    SATURATING_ADD, SATURATING_SUB, SATURATING_MUL,
    WRAPPING_ADD, WRAPPING_SUB, WRAPPING_MUL,
    NOT_INTRINSIC
} Intrinsic;

Reason scalar_intrinsic(Intrinsic kind, Type type, uint64_t x, uint64_t y, uint64_t z, uint64_t *out);
Intrinsic math_intrinsic_kind(Token *name);
unsigned math_intrinsic_arity(Intrinsic kind);
Type math_scalar_type(Token *name, Intrinsic kind, Type operands, Type condition);
unsigned math_scalar_reasons(Intrinsic kind, Type operands);

enum { VECTOR_SUM, VECTOR_ANY, VECTOR_ALL };

enum { TAG_ARM = 1 << 18, TAG_FIRST = 1 << 19, INDEX_ARM = 1 << 20 };
enum { GOTO_DIRECT = 2, GOTO_INDEXED = 3 };

static inline bool typed_integer_input(const Instruction *op) {
    return op->op == INPUT_INT || op->op == PARSE_INT;
}

static inline bool typed_unit_scale(const Instruction *op) {
    return op->op == UNIT_SCALE && !op->pins;
}

static inline bool typed_scalar_kernel(const Instruction *op) {
    return op->op == POWER_MOD ||
           (op->op == INTRINSIC && (op->imm >> 8) == SOFTWARE_MULTIPLY_ADD);
}

static inline bool typed_runtime_scalar(const Instruction *op) {
    return op->op == CPU_HERE || op->op == THREAD_AVAILABLE ||
           op->op == RANDOM_VALUE || op->op == TIME_SLOT;
}

static inline bool typed_scalar_print(const Instruction *op) {
    Type type = (Type)op->imm;
    return op->op == PRINT && !(op->imm & END_PRINT) &&
           (integer(type) || floating(type) || unqualified(type) == BOOL);
}

static inline bool typed_scalar_format(const Instruction *op) {
    Type type = (Type)op->imm;
    return op->op == FORMAT && op->a && !op->b && !op->c &&
           (integer(type) || floating(type) || unqualified(type) == BOOL);
}

static inline unsigned native_format_shape_words(const Instruction *op) {
    if (op->op != TEXT_FORMAT || !op->text) return 0;
    unsigned parts = (unsigned)(op->imm & TEXT_PARTS), words = 0;
    for (unsigned j = 0; j < parts; ++j) {
        unsigned width = format_part_words((unsigned char)op->text[j]);
        if (!width) return 0;
        words += width;
    }
    return words <= MAX_STACK / sizeof(uint64_t) ? words : 0;
}

static inline unsigned native_format_words(const Instruction *op) {
    return (op->imm >> 16 || !op->scratch) ? native_format_shape_words(op) : 0;
}

static inline bool tag_arm(const Instruction *op) {
    return op->op == IF_COMPARE && (op->imm & TAG_ARM);
}

static inline bool index_table(const Instruction *op) {
    return tag_arm(op) && (op->imm & TAG_FIRST) && (op->imm & INDEX_ARM);
}

static inline bool omitted_check(const Instruction *op) {
    return op->op == CHECK_SCOPE || (op->discharged & (1u << P_PRECHECK)) ||
           (op->op == FAIL && (op->discharged & (1u << P_INDEX)));
}

enum { ENCODE_SHORT = 1, ENCODE_VEX, ENCODE_EVEX, CAP_YMM };

static inline bool vex_only(unsigned encoding) {
    return (encoding & 3) == ENCODE_VEX;
}

static inline bool evex_only(unsigned encoding) {
    return (encoding & 3) == ENCODE_EVEX;
}

static inline bool short_code(unsigned encoding) {
    return (encoding & 3) == ENCODE_SHORT;
}

static inline bool capped_vector(unsigned encoding) {
    return (encoding & CAP_YMM) || vex_only(encoding);
}

bool valid_encoding(unsigned encoding, unsigned profile);

enum { LEA_ADD = 1, CONSTANT_DIVISOR = 10, BMI2_SHIFT, SHIFT_FORM = 64 };

enum {
    PREFER_LEA = 1, PREFER_SHIFT = 2, PREFER_BMI2 = 4, PREFER_CMOV = 8,
    AVOID_DIV = 16, AVOID_GATHER = 32, AVOID_MICROCODED = 64, SHIFT_FIRST = 128,
    SELECTION_PREFER = PREFER_LEA | PREFER_SHIFT | PREFER_BMI2 | PREFER_CMOV,
    SELECTION_AVOID = AVOID_DIV | AVOID_GATHER | AVOID_MICROCODED
};

static inline bool valid_selection(unsigned rules) {
    return (rules & (SELECTION_PREFER | SELECTION_AVOID)) && rules <= 255 &&
           (!(rules & SHIFT_FIRST) || (rules & PREFER_SHIFT));
}

static inline bool form_name(Token *form) {
    return form && (is(form, "lea") || is(form, "shift") || is(form, "cmov") || is(form, "bmi2"));
}

static inline bool lea_factor(uint64_t factor) {
    return factor == 2 || factor == 3 || factor == 4 || factor == 5 || factor == 8 || factor == 9;
}

static inline bool valid_form(unsigned form, Operator op, Type type) {
    if (form == CONSTANT_DIVISOR)
        return (integer(type) && (op == FLOOR_DIV || op == MOD)) || (op == DIV && (integer(type) || floating(type)));
    if (!integer(type)) return false;
    if (form == BMI2_SHIFT) return op == LEFT || op == RIGHT;
    if (op == ADD) return form == LEA_ADD;
    if (op != MUL) return false;
    if (form < SHIFT_FORM) return lea_factor(form);
    return form > SHIFT_FORM && form - SHIFT_FORM < width(type) - !unsigned_type(type);
}

bool valid_divisor(const Instruction *op);

static inline bool vector_op(Instruction *op) {
    return (op->op >= VECTOR_BUILD && op->op <= VECTOR_FMA) || (op->op == COPY && vector_type(op->imm));
}

static inline bool wide_integer(Instruction *op, Type lane) {
    return (op->op == VECTOR_MATH && (lane == BOOL || (op->imm >> 8) == NEG)) ||
           (op->op == VECTOR_COMPARE && lane == BOOL);
}

static inline Type vector_operand(Instruction *op, unsigned position) {
    Type type = op->imm & 255;
    if (position == 0) {
        if (op->op == VECTOR_REDUCE) return UNKNOWN;
        if (op->op == VECTOR_COMPARE) return vector_mask(type);
    }
    if (position == 1) {
        if (op->op == VECTOR_BUILD || op->op == VECTOR_SPLAT) return UNKNOWN;
        if (op->op == VECTOR_SELECT) return vector_mask(type);
    }
    return type;
}

static inline int vector_slots(Instruction *op, unsigned position) {
    if (op->op == VECTOR_BUILD && position == 1) return vector_lanes(op->imm & 255);
    Type type = vector_operand(op, position);
    return type ? vector_lanes(type) : 1;
}

#endif
