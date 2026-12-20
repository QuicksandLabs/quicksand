#include "range.h"

RangeFact limits_of(Type type) {
    if (sequence(type)) return interval(0, INT32_MAX);
    if (unqualified(type) == BOOL) return interval(0, 1);
    if (!representable(type)) return unconstrained();
    int64_t high = (int64_t)maximum(type);
    return interval(unsigned_type(type) ? 0 : -high - 1, high);
}

RangeFact range_convert(Instruction *op, RangeFact value, unsigned *safe) {
    Type from = op->imm & 255, type = op->imm >> 8;
    RangeFact result = limits_of(type);
    if (!representable(from) || !representable(type)) return result;
    value = bounded_fact(value, limits_of(from));
    if (value.lo >= result.lo && value.hi <= result.hi) {
        *safe |= 1u << P_CAST;
        return value;
    }
    return type & WRAP ? result : bounded_fact(value, result);
}

static RangeFact checked(Type type, __int128_t low, __int128_t high, unsigned *safe) {
    RangeFact result = limits_of(type);
    if (low >= result.lo && high <= result.hi) {
        *safe |= 1u << P_OVERFLOW;
        return interval((int64_t)low, (int64_t)high);
    }
    if ((type & WRAP) || low > result.hi || high < result.lo) return result;
    if (low > result.lo) result.lo = (int64_t)low;
    if (high < result.hi) result.hi = (int64_t)high;
    return result;
}

static RangeFact product(Type type, RangeFact a, __int128_t low, __int128_t high, unsigned *safe) {
    __int128_t values[] = {a.lo * low, a.hi * low, a.lo * high, a.hi * high};
    __int128_t min = values[0], max = values[0];
    for (unsigned j = 1; j < 4; ++j) {
        if (values[j] < min) min = values[j];
        if (values[j] > max) max = values[j];
    }
    return checked(type, min, max, safe);
}

RangeFact range_math(Instruction *op, RangeFact a, RangeFact b, unsigned *safe) {
    Type type = op->imm & 255;
    Operator kind = op->imm >> 8;
    if (!representable(type)) return unconstrained();
    RangeFact full = limits_of(type);
    a = bounded_fact(a, full);
    b = bounded_fact(b, full);
    switch (kind) {
    case ADD: return checked(type, (__int128_t)a.lo + b.lo, (__int128_t)a.hi + b.hi, safe);
    case SUB: return checked(type, (__int128_t)a.lo - b.hi, (__int128_t)a.hi - b.lo, safe);
    case NEG: return checked(type, -(__int128_t)a.hi, -(__int128_t)a.lo, safe);
    case POS: return a;
    case MUL: return product(type, a, b.lo, b.hi, safe);
    case LEFT: case RIGHT:
        if (b.lo < 0 || b.hi >= width(type)) return full;
        *safe |= 1u << P_SHIFT;
        if (kind == RIGHT) return full;
        return product(type, a, (__int128_t)1 << b.lo, (__int128_t)1 << b.hi, safe);
    case BIT_AND:
        if (b.lo >= 0) return interval(0, b.hi);
        if (a.lo >= 0) return interval(0, a.hi);
        return full;
    case FLOOR_DIV: case MOD: case DIV:
        if (b.nonzero) *safe |= 1u << P_ZERO;
        if (kind == DIV) return unconstrained();
        if (a.lo > full.lo || b.lo > -1 || b.hi < -1) *safe |= 1u << P_OVERFLOW;
        if (kind == MOD && b.lo > 0) return interval(0, b.hi - 1);
        if (kind == MOD && b.hi < 0) return interval(b.lo + 1, 0);
        if (kind == FLOOR_DIV && a.lo >= 0 && b.lo > 0)
            return interval(a.lo / b.hi, a.hi / b.lo);
        return full;
    default: return full;
    }
}

static void exclude(RangeFact *a, int64_t n) {
    if (!n) a->nonzero = true;
    if (a->lo == a->hi) return;
    if (a->lo == n) ++a->lo;
    if (a->hi == n) --a->hi;
}

static bool less(RangeFact a, RangeFact b, bool strict) {
    if (a.hi < b.lo || (!strict && a.hi == b.lo)) return true;
    if (!b.length) return false;
    return a.below == b.length || (!strict && (a.ceiling == b.length || a.length == b.length));
}

static bool holds(RangeFact a, RangeFact b, Operator op, bool equal) {
    switch (op) {
    case EQ: return equal;
    case NE: return less(a, b, true) || less(b, a, true) ||
                    (a.nonzero && !b.lo && !b.hi) || (b.nonzero && !a.lo && !a.hi);
    case LT: return less(a, b, true);
    case LE: return equal || less(a, b, false);
    case GT: return less(b, a, true);
    case GE: return equal || less(b, a, false);
    default: return false;
    }
}

static const Operator inverse[] = {[EQ] = NE, [NE] = EQ, [LT] = GE, [LE] = GT, [GT] = LE, [GE] = LT};

unsigned comparison_paths(RangeFact *values, Instruction *test) {
    Type type = test->imm & 255;
    Operator op = (test->imm >> 8) & 255;
    if ((!representable(type) && unqualified(type) != BOOL) || op < EQ || op > GE) return BOTH_PATHS;
    RangeFact limit = limits_of(type);
    RangeFact a = bounded_fact(values[test->a], limit), b = bounded_fact(values[test->b], limit);
    bool equal = test->a == test->b || (a.lo == a.hi && b.lo == b.hi && a.lo == b.lo) ||
                 (a.length && a.length == b.length);
    if (holds(a, b, op, equal)) return ONLY_JUMP;
    if (holds(a, b, inverse[op], equal)) return ONLY_NEXT;
    return BOTH_PATHS;
}

void refine(RangeFact *values, Instruction *test, bool taken) {
    Type type = test->imm & 255;
    if (!representable(type) || test->a == test->b) return;
    Operator op = (test->imm >> 8) & 255;
    if (op < EQ || op > GE) return;
    if (!taken) op = inverse[op];
    int x = test->a, y = test->b;
    if (op == GT || op == GE) {
        x = test->b;
        y = test->a;
        op = op == GT ? LT : LE;
    }
    RangeFact limit = limits_of(type);
    RangeFact a = bounded_fact(values[x], limit), b = bounded_fact(values[y], limit);
    if (op == EQ) {
        if (a.lo > b.hi || a.hi < b.lo) return;
        a = bounded_fact(a, b);
        b = bounded_fact(b, a);
        a.nonzero = b.nonzero = a.nonzero || b.nonzero;
    } else if (op == NE) {
        if (b.lo == b.hi) exclude(&a, b.lo);
        if (a.lo == a.hi) exclude(&b, a.lo);
    } else {
        int strict = op == LT;
        if (a.lo > b.hi || (strict && a.lo == b.hi)) return;
        if (a.hi > b.hi - strict) a.hi = b.hi - strict;
        if (b.lo < a.lo + strict) b.lo = a.lo + strict;
        if (b.below) a.below = b.below;
        uint16_t base = b.length ? b.length : b.ceiling;
        if (base) {
            if (strict) a.below = base;
            else {
                if (a.ceiling != base) a.slack = 0;
                a.ceiling = base;
            }
        }
    }
    values[x] = a;
    values[y] = b;
}
