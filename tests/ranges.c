#include "range.h"
#include "numeric.h"
#include <assert.h>

static uint64_t next_word(void) {
    static uint64_t seed = UINT64_C(0x73a1efc02254d983);
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static bool contains(RangeFact range, int64_t n) {
    return range.lo <= n && n <= range.hi && (n || !range.nonzero);
}

static RangeFact around(Type t, int64_t x) {
    RangeFact range = limits_of(t);
    switch (next_word() & 3) {
    case 0: return interval(x, x);
    case 1: return interval(x, range.hi);
    case 2: return interval(range.lo, x);
    default: return range;
    }
}

static void arithmetic(Type type, Operator kind, int64_t x, int64_t y, RangeFact a, RangeFact b) {
    Instruction op = {.op = MATH, .imm = type | (kind << 8)};
    unsigned safe = 0;
    RangeFact result = range_math(&op, a, b, &safe);
    uint64_t value;
    Fault fault = calculate(type, kind, (uint64_t)x, (uint64_t)y, &value);
    if (fault == OVERFLOW) assert(!(safe & (1u << P_OVERFLOW)));
    if (fault == ZERO_DIVISOR) assert(!(safe & (1u << P_ZERO)));
    if (fault == SHIFT_RANGE) assert(!(safe & (1u << P_SHIFT)));
    if (fault == VALID && kind != DIV) assert(contains(result, signed_bits(value)));
}

static void check(Type type, int64_t x, int64_t y) {
    static const Operator kinds[] = {ADD, SUB, MUL, DIV, FLOOR_DIV, MOD, LEFT, RIGHT, BIT_AND, BIT_OR, BIT_XOR, NEG};
    RangeFact a = around(type, x), b = around(type, y);
    for (unsigned j = 0; j < sizeof(kinds) / sizeof(*kinds); ++j) {
        arithmetic(type, kinds[j], x, y, a, b);
        arithmetic(type | WRAP, kinds[j], x, y, a, b);
    }
    for (Operator kind = EQ; kind <= GE; ++kind) {
        Instruction op = {.op = COMPARE, .imm = type | (kind << 8), .a = 1, .b = 2};
        RangeFact slots[] = {unconstrained(), a, b};
        bool actual = relation(kind, (x > y) - (x < y));
        unsigned paths = comparison_paths(slots, &op);
        assert(paths == BOTH_PATHS || paths == (actual ? ONLY_JUMP : ONLY_NEXT));
        refine(slots, &op, actual);
        assert(contains(slots[1], x));
        assert(contains(slots[2], y));
    }
    for (Type target = I8; target <= U64; ++target) {
        Instruction op = {.op = CONVERT, .imm = type | (target << 8)};
        unsigned safe = 0;
        RangeFact result = range_convert(&op, a, &safe);
        uint64_t value;
        if (convert_bits(type, target, (uint64_t)x, &value) == VALID)
            assert(contains(result, signed_bits(value)));
        else assert(!(safe & (1u << P_CAST)));
    }
}

int main(void) {
    unsigned cases = 0;
    for (Type type = I8; type <= I64; ++type) {
        RangeFact full = limits_of(type);
        if (width(type) == 8) {
            for (int64_t x = full.lo; x <= full.hi; ++x) {
                for (int64_t y = full.lo; y <= full.hi; ++y) {
                    check(type, x, y);
                    ++cases;
                }
            }
        }
        int64_t edges[] = {full.lo, full.lo + 1, -1, 0, 1, 2, width(type) - 1, width(type), full.hi - 1, full.hi};
        for (unsigned j = 0; j < 20000; ++j) {
            int64_t x = signed_bits(normalize(type, next_word()));
            int64_t y = signed_bits(normalize(type, next_word()));
            if (j % 2) x = signed_bits(normalize(type, (uint64_t)edges[next_word() % 10]));
            if (j % 3) y = signed_bits(normalize(type, (uint64_t)edges[next_word() % 10]));
            check(type, x, y);
            ++cases;
        }
    }
    printf("%u pairs checked against range transfer, refinement and conversion rules\n", cases);
    return 0;
}
