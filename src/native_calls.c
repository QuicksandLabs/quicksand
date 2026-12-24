#include "check.h"
#include "native_fma.h"
#include "native_integer.h"
#include "native_ops.h"
#include "native_target.h"

Intrinsic math_intrinsic_kind(Token *name) {
    if (is(name, "popcount")) return BIT_COUNT;
    if (is(name, "lzcnt")) return LEADING_ZEROS;
    if (is(name, "tzcnt")) return TRAILING_ZEROS;
    if (is(name, "mulhi")) return MULTIPLY_HIGH;
    if (is(name, "select")) return SELECT_VALUE;
    if (is(name, "sqrt")) return SQUARE_ROOT;
    if (is(name, "fma")) return FUSED_MULTIPLY_ADD;
    if (is(name, "abs")) return ABSOLUTE_VALUE;
    if (is(name, "gcd")) return GREATEST_DIVISOR;
    if (is(name, "isqrt")) return INTEGER_SQRT;
    if (is(name, "ilog2")) return INTEGER_LOG2;
    if (is(name, "pow_mod")) return MODULAR_POWER;
    if (is(name, "checked_add")) return CHECKED_ADD;
    if (is(name, "checked_sub")) return CHECKED_SUB;
    if (is(name, "checked_mul")) return CHECKED_MUL;
    if (is(name, "saturating_add")) return SATURATING_ADD;
    if (is(name, "saturating_sub")) return SATURATING_SUB;
    if (is(name, "saturating_mul")) return SATURATING_MUL;
    if (is(name, "wrapping_add")) return WRAPPING_ADD;
    if (is(name, "wrapping_sub")) return WRAPPING_SUB;
    if (is(name, "wrapping_mul")) return WRAPPING_MUL;
    return NOT_INTRINSIC;
}

bool math_member(Token *name) {
    return math_intrinsic_kind(name) != NOT_INTRINSIC;
}

unsigned math_intrinsic_arity(Intrinsic kind) {
    return kind == SELECT_VALUE || kind == FUSED_MULTIPLY_ADD || kind == MODULAR_POWER ? 3 :
           kind == MULTIPLY_HIGH || kind == GREATEST_DIVISOR || kind >= CHECKED_ADD ? 2 : 1;
}

Type math_scalar_type(Token *name, Intrinsic kind, Type type, Type condition) {
    bool real = kind == SQUARE_ROOT || kind == FUSED_MULTIPLY_ADD;
    bool counter = kind == BIT_COUNT || kind == LEADING_ZEROS || kind == TRAILING_ZEROS;
    bool accepts_real = kind == ABSOLUTE_VALUE || kind == INTEGER_SQRT;
    if (kind >= ABSOLUTE_VALUE && !integer(type) && !(accepts_real && floating(type)))
        error(name, "%s needs %s operands", name->text, accepts_real ? "numeric" : "integer");
    if (real && !floating(type)) error(name, "%s needs floating-point operands", name->text);
    if ((counter || kind == MULTIPLY_HIGH) && !integer(type)) error(name, "%s needs integer operands", name->text);
    if (kind == SELECT_VALUE) {
        if (unqualified(condition) != BOOL) error(name, "condition requires bool");
        if (!integer(type) && !floating(type) && unqualified(type) != BOOL)
            error(name, "select requires two scalar alternatives");
    }
    return counter ? I32 | (type & TAINT) :
           kind == INTEGER_SQRT && floating(type) ? U64 | (type & TAINT) :
           type | (kind == SELECT_VALUE ? condition & TAINT : 0);
}

unsigned math_scalar_reasons(Intrinsic kind, Type type) {
    bool sign = integer(type) && !unsigned_type(type);
    if (kind == MODULAR_POWER) return (1u << P_ZERO) | (sign ? ABSENT_MASK : 0);
    if (kind == ABSOLUTE_VALUE || kind == GREATEST_DIVISOR)
        return sign && !(type & WRAP) ? 1u << P_OVERFLOW : 0;
    if (kind == INTEGER_LOG2 || (kind == INTEGER_SQRT && (sign || floating(type))) ||
        (kind >= CHECKED_ADD && kind <= CHECKED_MUL)) return ABSENT_MASK;
    return 0;
}

static uint64_t square_root(Type type, uint64_t bits) {
    double value = real_bits(bits);
    if (unqualified(type) == F32) {
        float x = (float)value;
        __asm__("sqrtss %1, %0" : "=x"(x) : "x"(x));
        return bits_real((double)x);
    }
    __asm__("sqrtsd %1, %0" : "=x"(value) : "x"(value));
    return bits_real(value);
}

static uint64_t evaluate_intrinsic(Intrinsic kind, Type type, uint64_t a, uint64_t b, uint64_t c) {
    if (kind == SOFTWARE_MULTIPLY_ADD) kind = FUSED_MULTIPLY_ADD;
    if (kind >= SCALAR_BIT_COUNT && kind <= SCALAR_TRAILING_ZEROS)
        kind = (Intrinsic)(kind - SCALAR_BIT_COUNT + BIT_COUNT);
    if (kind == SELECT_VALUE) return a ? b : c;
    if (kind == FUSED_MULTIPLY_ADD) return fused_bits(type, a, b, c);
    if (kind == SQUARE_ROOT) return square_root(type, a);
    unsigned bits = width(type);
    uint64_t value = a & (UINT64_MAX >> (64 - bits));
    if (kind == BIT_COUNT) return (unsigned)__builtin_popcountll(value);
    if (kind == LEADING_ZEROS) return value ? (unsigned)__builtin_clzll(value) - (64 - bits) : bits;
    if (kind == TRAILING_ZEROS) return value ? (unsigned)__builtin_ctzll(value) : bits;
    __uint128_t product = unsigned_type(type) ? (__uint128_t)value * b :
                          (__uint128_t)((__int128_t)signed_bits(a) * signed_bits(b));
    return normalize(type, (uint64_t)(product >> bits));
}

static Intrinsic lowering(Intrinsic kind, unsigned facilities) {
    if (kind == BIT_COUNT && !(facilities & CPU_HAS_POPCNT)) return SCALAR_BIT_COUNT;
    if (kind == LEADING_ZEROS && !(facilities & CPU_HAS_LZCNT)) return SCALAR_LEADING_ZEROS;
    if (kind == TRAILING_ZEROS && !(facilities & CPU_HAS_TZCNT)) return SCALAR_TRAILING_ZEROS;
    if (kind == FUSED_MULTIPLY_ADD && !(facilities & CPU_HAS_FMA)) return SOFTWARE_MULTIPLY_ADD;
    return kind;
}

Reason scalar_intrinsic(Intrinsic kind, Type type, uint64_t x, uint64_t y, uint64_t z, uint64_t *result) {
    if (kind < ABSOLUTE_VALUE) {
        *result = evaluate_intrinsic(kind, type, x, y, z);
        return R_OK;
    }
    if (kind >= WRAPPING_ADD) fatal("invalid lowered scalar intrinsic");
    if (kind == INTEGER_SQRT && floating(type)) {
        double value = real_bits(x);
        if (!(value >= 0 && value < 0x1p64)) return R_ABSENT;
        x = (uint64_t)value;
        type = U64;
    }
    if (kind == MODULAR_POWER) return modular_power(type, x, y, z, result);
    if (kind == ABSOLUTE_VALUE && floating(type)) {
        *result = x & ~(UINT64_C(1) << 63);
        return R_OK;
    }
    if (kind == ABSOLUTE_VALUE || kind == GREATEST_DIVISOR) {
        if (negative(type, x)) x = -x;
        if (negative(type, y)) y = -y;
        while (y) {
            uint64_t remainder = x % y;
            x = y;
            y = remainder;
        }
        if (!(type & WRAP) && x > maximum(type)) return P_OVERFLOW;
        *result = normalize(type, x);
        return R_OK;
    }
    if (kind == INTEGER_LOG2 || kind == INTEGER_SQRT) {
        if (negative(type, x) || (!x && kind == INTEGER_LOG2)) return R_ABSENT;
        if (kind == INTEGER_LOG2) *result = 63 - __builtin_clzll(x);
        else if (!x) *result = 0;
        else {
            uint64_t root = UINT64_C(1) << ((65 - __builtin_clzll(x)) / 2);
            for (;;) {
                uint64_t next = (root + x / root) / 2;
                if (next >= root) break;
                root = next;
            }
            *result = root;
        }
        return R_OK;
    }
    bool clamp = kind >= SATURATING_ADD;
    Operator operation = (Operator)(kind - (clamp ? SATURATING_ADD : CHECKED_ADD));
    if (calculate(type & ~WRAP, operation, x, y, result) == VALID) return R_OK;
    if (!clamp) return R_ABSENT;
    bool low = unsigned_type(type) ? operation == SUB :
               negative(type, x) != (operation == MUL && negative(type, y));
    *result = low ? -negative_limit(type) : maximum(type);
    return R_OK;
}

static Ref integer_call(Check *s, Token *name, Intrinsic kind, Type type, Ref *args, bool known) {
    if (kind == ABSOLUTE_VALUE && unsigned_type(type)) return args[0];
    if (kind >= WRAPPING_ADD) {
        args[0].type |= WRAP;
        args[1].type |= WRAP;
        Ref result = math_op(s, name, (Operator)(kind - WRAPPING_ADD), args[0], args[1]);
        result.type = type;
        return result;
    }
    uint64_t bits;
    bool real_root = kind == INTEGER_SQRT && floating(type);
    Type output = real_root ? U64 | (type & TAINT) : type;
    if (known && !s->unevaluated) {
        Reason reason = scalar_intrinsic(kind, type, args[0].bits, args[1].bits, args[2].bits, &bits);
        if (reason == R_OK) return constant(s, name, output, bits);
        if (reason != R_ABSENT) constant_failure(s, name, reason);
        return constant_absent(s, name, output);
    }
    int dst = slots(s, name, 1);
    Opcode code = kind == MODULAR_POWER ? POWER_MOD : INTRINSIC;
    Instruction *op = emit(s, name, code, dst, args[0].slot, args[1].slot, type | (kind << 8));
    op->c = args[2].slot;
    op->reasons = math_scalar_reasons(kind, type);
    if (kind == MODULAR_POWER) {
        if (args[2].known && args[2].bits) op->reasons &= ~(1u << P_ZERO);
        if (args[1].known && !negative(type, args[1].bits)) op->reasons &= ~ABSENT_MASK;
    }
    if (op->reasons) fallible(s, op, families(op->reasons));
    return reference(dst, output);
}

Ref native_call(Check *s, Node *n, Type expected) {
    Token *name = n->kind == METHOD ? n->name : n->a->token;
    Intrinsic kind = math_intrinsic_kind(name);
    if (kind == NOT_INTRINSIC) error(name, "unknown math member '%s'", name->text);
    unsigned arity = math_intrinsic_arity(kind);
    unsigned count = 0;
    Node *nodes[3] = {0};
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name) error(arg->name, "%s takes positional arguments", name->text);
        if (count < arity) nodes[count] = arg->a;
        ++count;
    }
    if (count != arity) error(name, "%s requires %u argument%s", name->text, arity, arity == 1 ? "" : "s");
    bool real = kind == SQUARE_ROOT || kind == FUSED_MULTIPLY_ADD;
    bool counter = kind == BIT_COUNT || kind == LEADING_ZEROS || kind == TRAILING_ZEROS;
    Type hint = counter ? UNKNOWN : expected;
    bool whole = kind >= ABSOLUTE_VALUE;
    if (whole && !integer(hint) && !(kind == ABSOLUTE_VALUE && floating(hint))) hint = UNKNOWN;
    if (real && !floating(hint)) hint = F64;
    Ref args[3] = {0};
    Type type = UNKNOWN;
    unsigned first = kind == SELECT_VALUE;
    if (first) {
        args[0] = value(s, nodes[0], UNKNOWN);
        if (unqualified(args[0].type) != BOOL && !mask_type(args[0].type)) error(name, "condition requires bool");
    }
    for (unsigned i = first; i < arity; ++i) {
        if (literal(nodes[i])) continue;
        args[i] = value(s, nodes[i], UNKNOWN);
        if (vector_type(args[i].type)) type = args[i].type;
        else if (!vector_type(type)) type = type_concrete_join(type, args[i].type, name);
    }
    for (unsigned i = first; i < arity; ++i) {
        if (!literal(nodes[i])) continue;
        Type context = type ? type : hint;
        if (vector_type(context)) context = vector_scalar(context);
        Token *number = nodes[i]->kind == UNARY ? nodes[i]->a->token : nodes[i]->token;
        if (number->kind == REAL && integer(context)) context = UNKNOWN;
        args[i] = value(s, nodes[i], context);
        if (!vector_type(type)) type = type_concrete_join(type, args[i].type, name);
    }
    bool accepts_real = kind == ABSOLUTE_VALUE || kind == INTEGER_SQRT;
    if (whole && !integer(type) && !(accepts_real && floating(type)))
        error(name, "%s needs %s operands", name->text, accepts_real ? "numeric" : "integer");
    if (vector_type(type) || mask_type(args[0].type)) return vector_intrinsic(s, name, args);
    Type result = math_scalar_type(name, kind, type, args[0].type);
    if (s->program->library && floating(type)) unsupported(name, "floating operations in a C export");
    bool known = true;
    for (unsigned i = 0; i < arity; ++i) {
        if (i >= first) args[i] = convert(s, name, args[i], type, false);
        known &= args[i].known;
    }
    if (whole) return integer_call(s, name, kind, type, args, known);
    if (known) return constant(s, name, result, evaluate_intrinsic(kind, type, args[0].bits, args[1].bits, args[2].bits));
    Intrinsic implementation = lowering(kind, profile_features(lowering_profile(s)));
    if (evex_only(s->encoding) && kind == FUSED_MULTIPLY_ADD) implementation = kind;
    int dst = slots(s, name, 1);
    Instruction *op = emit(s, name, INTRINSIC, dst, args[0].slot, args[1].slot, type | (implementation << 8));
    op->c = args[2].slot;
    return reference(dst, result);
}
