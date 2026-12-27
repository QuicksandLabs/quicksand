#include "check.h"
#include "native_target.h"
#include "native_ops.h"
#include <pthread.h>

static const char *const vector_names[] = {
    "float2", "float3", "float4", "float8", "double2", "double3", "double4",
    "int2", "int3", "int4", "mask2", "mask3", "mask4", "mask8",
    "float16", "double8", "mask16"
};

enum { SMALL_VECTORS = VM8 - VF2 + 1, VECTOR_TYPES = SMALL_VECTORS + VM16 - VF16 + 1 };

Type vector_name(const char *name) {
    Type first;
    size_t length;
    switch (name[0]) {
    case 'f': first = VF2; length = 5; break;
    case 'd': first = VD2; length = 6; break;
    case 'i': first = VI2; length = 3; break;
    case 'm': first = VM2; length = 4; break;
    default: return UNKNOWN;
    }
    if (strncmp(name, vector_names[first - VF2], length)) return UNKNOWN;
    char lane = name[length];
    if (lane == '1' && name[length + 1] == '6' && !name[length + 2])
        return first == VF2 ? VF16 : first == VM2 ? VM16 : UNKNOWN;
    if (!lane || name[length + 1]) return UNKNOWN;
    if (lane >= '2' && lane <= '4') return first + (Type)(lane - '2');
    if (lane == '8' && (first == VF2 || first == VM2)) return first + 3;
    if (lane == '8' && first == VD2) return VD8;
    return UNKNOWN;
}

static Record records[VECTOR_TYPES];
static pthread_once_t initialized = PTHREAD_ONCE_INIT;

static void vector_records(void) {
    static Token names[VECTOR_TYPES], components[4];
    static char *const labels[] = {"x", "y", "z", "w"};
    static Field fields[VECTOR_TYPES][MAX_VECTOR_LANES];
    static Type flat[VECTOR_TYPES][MAX_VECTOR_LANES];
    for (int i = 0; i < 4; ++i)
        components[i] = (Token){.kind = NAME, .text = labels[i], .length = 1};
    for (unsigned i = 0; i < VECTOR_TYPES; ++i) {
        Type t = i < SMALL_VECTORS ? VF2 + i : VF16 + i - SMALL_VECTORS;
        int count = vector_lanes(t);
        unsigned bytes = vector_bytes(t);
        names[i] = (Token){.kind = NAME, .text = (char *)vector_names[i], .length = strlen(vector_names[i])};
        records[i] = (Record){.name = &names[i], .type = t, .fields = fields[i], .flat = flat[i],
                              .count = count, .slots = count, .bytes = bytes, .alignment = bytes, .defined = true};
        for (int j = 0; j < count; ++j) {
            flat[i][j] = vector_scalar(t);
            fields[i][j] = (Field){.type = flat[i][j], .offset = j, .byte_offset = (unsigned)j * (vector_scalar(t) == F64 ? 8u : 4u),
                                   .name = count <= 4 ? &components[j] : NULL};
        }
    }
}

void reset_vectors(void) {
    pthread_once(&initialized, vector_records);
    vector_records();
}

Record *vector_record(Type type) {
    pthread_once(&initialized, vector_records);
    Type t = unqualified(type);
    return &records[t <= VM8 ? t - VF2 : SMALL_VECTORS + t - VF16];
}

static Ref vector_result(Check *s, Token *t, Opcode op, Type result, Ref a, Ref b, Ref c, uint64_t imm) {
    if (s->program->library) unsupported(t, "vectors in a C export");
    int dst = slots(s, t, value_slots(result));
    emit(s, t, op, dst, a.slot, b.slot, imm)->c = c.slot;
    return reference(dst, result);
}

Ref vector_constructor(Check *s, Node *n, Type type) {
    Token *t = n->a->token;
    Type lane = vector_scalar(type);
    int count = vector_lanes(type);
    int base = slots(s, t, count);
    unsigned present = 0;
    int position = 0;
    for (Node *arg = n->b; arg; arg = arg->next, ++position) {
        int index = position;
        if (arg->name) {
            const char *label = "xyzw";
            const char *at = strchr(label, *arg->name->text);
            if (count > 4 || !at || arg->name->length != 1 || at - label >= count)
                error(arg->name, "invalid lane name for %s", type_string(type));
            index = (int)(at - label);
        }
        if (index >= count || (present & (1u << index))) error(arg->token, "extra or duplicate vector lane");
        present |= 1u << index;
        Ref part = value(s, arg->a, literal(arg->a) ? lane : UNKNOWN);
        type |= part.type & TAINT;
        part = convert(s, arg->token, part, lane | (part.type & TAINT), false);
        emit(s, arg->token, COPY, base + index, part.slot, 0, lane);
    }
    if (position != count) error(t, "%s requires %d lanes", type_string(type), count);
    return vector_result(s, t, VECTOR_BUILD, type, reference(base, lane), (Ref){0}, (Ref){0}, type);
}

static Ref broadcast(Check *s, Token *t, Ref v, Type type) {
    if (unqualified(v.type) == unqualified(type)) return v;
    if (vector_type(v.type)) error(t, "incompatible vector types %s and %s", type_string(v.type), type_string(type));
    Type lane = vector_scalar(type);
    v = convert(s, t, v, lane | (v.type & TAINT), false);
    return vector_result(s, t, VECTOR_SPLAT, type, v, (Ref){0}, (Ref){0}, type);
}

static Ref lane_math(Check *s, Token *t, Operator op, Type type, Ref a, Ref b) {
    Type result = op == DIV ? VD2 + unqualified(type) - VI2 : type;
    result |= type & TAINT;
    int count = vector_lanes(type);
    int dst = slots(s, t, count);
    Type lane = vector_scalar(type) | (type & TAINT);
    if (integer(lane) && op != DIV) lane |= WRAP;
    for (int j = 0; j < count; ++j) {
        Ref x = reference(a.slot + j, lane), y = reference(b.slot + j, lane);
        Ref v = math_op(s, t, op, x, y);
        emit(s, t, COPY, dst + j, v.slot, 0, v.type);
    }
    return reference(dst, result);
}

Type vector_operator_type(Token *t, Operator kind, Type type) {
    Type lane = vector_scalar(type);
    bool comparison = kind >= EQ && kind <= GE;
    bool bits = kind == BIT_AND || kind == BIT_OR || kind == BIT_XOR || kind == INVERT;
    if (kind == CONTAINS || (lane == BOOL && !bits && kind != NOT && kind != EQ && kind != NE) ||
        (floating(lane) && (bits || kind == LEFT || kind == RIGHT)) || (kind == NOT && lane != BOOL))
        error(t, "operator '%s' is not defined for %s", t->text, type_string(type));
    if (kind == DIV && lane == I32) return (VD2 + unqualified(type) - VI2) | (type & TAINT);
    return comparison ? vector_mask(type) | (type & TAINT) : type;
}

Ref vector_binary(Check *s, Token *t, Operator kind, Ref a, Ref b) {
    Type type = (vector_type(a.type) ? a.type : b.type) | ((a.type | b.type) & TAINT);
    Type lane = vector_scalar(type);
    bool comparison = kind >= EQ && kind <= GE;
    bool unary = kind >= NEG && kind <= POS;
    Type result = vector_operator_type(t, kind, type);
    a = broadcast(s, t, a, type);
    if (unary) b = (Ref){0};
    else b = broadcast(s, t, b, type);
    if (kind == POS) return a;
    if (kind == FLOOR_DIV || kind == MOD || kind == LEFT || kind == RIGHT || (kind == DIV && lane == I32))
        return lane_math(s, t, kind, type, a, b);
    return vector_result(s, t, comparison ? VECTOR_COMPARE : VECTOR_MATH, result, a, b, (Ref){0},
                         type | (kind << 8));
}

Ref vector_method(Check *s, Node *n, Ref v) {
    Token *t = n->name;
    bool mask = mask_type(v.type);
    unsigned kind = VECTOR_SUM;
    if (is(t, "dot") && !mask) {
        if (!n->b || n->b->next || n->b->name) error(t, "dot requires one vector");
        Ref b = value(s, n->b->a, UNKNOWN);
        if (!vector_type(b.type)) error(t, "dot requires a vector");
        v = vector_binary(s, t, MUL, v, b);
    } else {
        if (mask && is(t, "any")) kind = VECTOR_ANY;
        else if (mask && is(t, "all")) kind = VECTOR_ALL;
        else if (!is(t, "sum")) error(t, "unknown method '%s' on %s", t->text, type_string(v.type));
        if (n->b) error(t, "%s takes no arguments", t->text);
    }
    Type result = mask ? (kind == VECTOR_SUM ? I32 : BOOL) : vector_scalar(v.type);
    return vector_result(s, t, VECTOR_REDUCE, result | (v.type & TAINT), v, (Ref){0}, (Ref){0},
                         v.type | (kind << 8));
}

Ref vector_intrinsic(Check *s, Token *name, Ref *args) {
    Ref a = args[0], b = args[1], c = args[2];
    Type type = vector_type(a.type) ? a.type : vector_type(b.type) ? b.type : c.type;
    Type qualifier = (a.type | b.type | c.type) & TAINT;
    if (is(name, "select")) {
        type = vector_type(b.type) ? b.type : c.type;
        if (!vector_type(type)) error(name, "a vector mask requires vector alternatives");
        a = broadcast(s, name, a, vector_mask(type) | qualifier);
        b = broadcast(s, name, b, type | qualifier);
        c = broadcast(s, name, c, type | qualifier);
        return vector_result(s, name, VECTOR_SELECT, type | qualifier, a, b, c, type);
    }
    Type lane = vector_scalar(type);
    if (!floating(lane) || (!is(name, "fma") && !is(name, "sqrt")))
        error(name, "%s is not defined for %s", name->text, type_string(type));
    type |= qualifier;
    a = broadcast(s, name, a, type);
    if (is(name, "sqrt")) return vector_result(s, name, VECTOR_SQRT, type, a, b, c, type);
    b = broadcast(s, name, b, type);
    c = broadcast(s, name, c, type);
    unsigned features = profile_features(lowering_profile(s));
    if ((features & CPU_HAS_FMA) || evex_only(s->encoding) ||
        (vector_bytes(type) == 64 && !capped_vector(s->encoding) && (features & CPU_HAS_AVX512F)))
        return vector_result(s, name, VECTOR_FMA, type, a, b, c, type);
    int count = vector_lanes(type);
    int dst = slots(s, name, count);
    for (int j = 0; j < count; ++j)
        emit(s, name, INTRINSIC, dst + j, a.slot + j, b.slot + j, lane | (SOFTWARE_MULTIPLY_ADD << 8))->c = c.slot + j;
    return reference(dst, type);
}
