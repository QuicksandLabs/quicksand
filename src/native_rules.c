#include "check.h"
#include "native_ops.h"
#include "native_target.h"

static bool power_of_two(double x) {
    uint64_t bits = bits_real(x) & INT64_MAX;
    uint64_t fraction = bits & ((UINT64_C(1) << 52) - 1);
    unsigned exponent = (unsigned)(bits >> 52);
    if (!exponent) return fraction && !(fraction & (fraction - 1));
    return exponent < 2047 && !fraction;
}

bool valid_divisor(const Instruction *op) {
    Type type = op->imm & 255;
    uint64_t bits = op->divisor;
    if (integer(type) && normalize(type, bits) != bits) return false;
    if ((op->imm >> 8) != DIV) return bits != 0;
    double divisor = as_real(type, bits);
    if (!power_of_two(divisor)) return false;
    double reciprocal = 1.0 / divisor;
    if (!power_of_two(reciprocal)) return false;
    return unqualified(type) != F32 || ((float)divisor == divisor && (float)reciprocal == reciprocal);
}

static unsigned multiplication(unsigned rules, Type type, Ref factor) {
    if (!factor.known || factor.bits < 2 || negative(type, factor.bits)) return 0;
    bool shift = (rules & PREFER_SHIFT) && !(factor.bits & (factor.bits - 1));
    bool lea = (rules & PREFER_LEA) && lea_factor(factor.bits);
    if (shift && (!lea || (rules & SHIFT_FIRST))) return SHIFT_FORM + (unsigned)__builtin_ctzll(factor.bits);
    return lea ? (unsigned)factor.bits : 0;
}

void select_math(Check *s, Instruction *op, Ref a, Ref b) {
    Type type = op->imm & 255;
    Operator kind = op->imm >> 8;
    unsigned rules = s->rules;
    if ((kind == FLOOR_DIV || kind == MOD || kind == DIV) && b.known &&
        (rules & (AVOID_DIV | AVOID_MICROCODED)) && (integer(type) || kind == DIV)) {
        op->divisor = b.bits;
        if (valid_divisor(op)) op->form = CONSTANT_DIVISOR;
        return;
    }
    if (!integer(type)) return;
    if (kind == ADD && (rules & PREFER_LEA)) op->form = LEA_ADD;
    if (kind == MUL) {
        op->form = (uint8_t)multiplication(rules, type, a.known ? a : b);
        if (op->form && a.known) {
            op->a = b.slot;
            op->b = a.slot;
        }
    }
    if ((kind == LEFT || kind == RIGHT) && (rules & PREFER_BMI2) &&
        (profile_features(lowering_profile(s)) & CPU_HAS_BMI2)) op->form = BMI2_SHIFT;
}

static bool basic_instruction(Instruction *op) {
    Type type = op->imm & 255;
    switch (op->op) {
    case CONSTANT: case CONVERT: case MATH: case PREFETCH: case LENGTH:
    case IF_REASON: case FAIL: case CATCH: case JUMP: case IF_FALSE: case IF_TRUE:
    case IF_TAG: case IF_COMPARE: case FINISH: case PROPAGATE: case LABEL:
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case CHECK_SCOPE:
    case CPU_VALUE: case IF_CPU: case VECTOR_BUILD: case VECTOR_SPLAT: case VECTOR_MATH:
    case VECTOR_COMPARE: case VECTOR_SELECT: case VECTOR_REDUCE: case VECTOR_SQRT: case VECTOR_FMA:
    case PIN: case UNPIN: case CHECK_INDEX: case COV_MATCH: case COV_SAMPLE:
    case KEEP_ALIVE: case READ_BINDING: case WRITE_BINDING:
    case MUTATE_BINDING: case MOVE_BINDING: case END_BINDING: case PROOF_SITE: case PROOF_OLD:
        return true;
    case INTRINSIC:
        return (op->imm >> 8) != SOFTWARE_MULTIPLY_ADD;
    case COPY:
        return op->imm < 256 && (integer(type) || floating(type) || unqualified(type) == BOOL || vector_type(type));
    case COMPARE:
        return (op->imm >> 8) <= GE && (integer(type) || floating(type) || unqualified(type) == BOOL);
    case GET:
        type = element(instruction_type(op->imm));
        return integer(type) || floating(type) || unqualified(type) == BOOL;
    default: return false;
    }
}

static void enforce(Instruction *op, unsigned rules) {
    unsigned kind = (unsigned)(op->imm >> 8);
    bool division = op->op == POWER_MOD || (op->op == INTRINSIC && kind == GREATEST_DIVISOR) ||
                    (op->op == VECTOR_MATH && kind == DIV) ||
                    (op->op == MATH && (kind == DIV || kind == FLOOR_DIV || kind == MOD) &&
                     op->form != CONSTANT_DIVISOR);
    if (division && (rules & (AVOID_DIV | AVOID_MICROCODED)))
        error(op->token, "cannot avoid division here, a supported constant divisor is required");
    if ((rules & AVOID_MICROCODED) && (op->op == VECTOR_SQRT ||
        (op->op == INTRINSIC && (kind == SQUARE_ROOT || kind == INTEGER_SQRT))))
        error(op->token, "cannot rule out microcoded square root");
    if (!basic_instruction(op))
        error(op->token, "cannot verify the isel avoidance rule through a call or runtime helper");
}

bool selection_block(Check *s, Node *n) {
    if (s->program->arch != ARCH_AMD64)
        error(n->token, "x86 instruction selection is unavailable on %s", arch_name(s->program->arch));
    unsigned previous = s->rules;
    unsigned added = (unsigned)n->mode;
    Instruction *before = s->instance->last;
    if (added & (PREFER_LEA | PREFER_SHIFT)) s->rules &= ~SHIFT_FIRST;
    s->rules |= added;
    bool exits = statement(s, n->a);
    unsigned avoid = added & ~previous & SELECTION_AVOID;
    if (avoid) {
        for (Instruction *op = before ? before->next : s->instance->first; op; op = op->next)
            enforce(op, avoid);
    }
    s->rules = previous;
    return exits;
}

bool valid_encoding(unsigned encoding, unsigned profile) {
    if (encoding > (ENCODE_EVEX | CAP_YMM)) return false;
    if (vex_only(encoding)) return (profile_features(profile) & CPU_HAS_AVX) != 0;
    if (evex_only(encoding)) return (profile_features(profile) & CPU_HAS_AVX512F) != 0;
    return true;
}

void check_encoding(Check *s, Instruction *op) {
    unsigned encoding = op->encoding;
    if (!vex_only(encoding) && !evex_only(encoding)) return;
    unsigned target = lowering_profile(s);
    if (!valid_encoding(encoding, target))
        error(op->token, "encoding(%s) is unavailable on target %s",
              vex_only(encoding) ? "vex" : "evex", profile_text(target));
    if (evex_only(encoding) && vector_op(op) && !(profile_features(target) & CPU_HAS_AVX512VL) &&
        (capped_vector(encoding) || vector_bytes(op->imm & 255) < 64))
        error(op->token, "encoding(evex) requires AVX-512VL for this vector width");
}

bool encoding_block(Check *s, Node *n) {
    if (s->program->arch != ARCH_AMD64)
        error(n->name, "x86 encoding is unavailable on %s", arch_name(s->program->arch));
    unsigned previous = s->encoding;
    unsigned encoding = n->mode == CAP_YMM ? previous | CAP_YMM : (previous & CAP_YMM) | (unsigned)n->mode;
    unsigned profile = lowering_profile(s);
    if (!valid_encoding(encoding, profile))
        error(n->name, "encoding(%s) is unavailable on target %s", n->name->text, profile_text(profile));
    s->encoding = (uint8_t)encoding;
    bool exits = statement(s, n->a);
    s->encoding = (uint8_t)previous;
    return exits;
}
