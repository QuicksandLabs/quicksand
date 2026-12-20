#include "quartz_linear.h"

static bool sum(__int128_t a, __int128_t b, LinearRule rule, __int128_t *result) {
    __int128_t left, right;
    return !__builtin_mul_overflow(a, (__int128_t)rule.p, &left) &&
           !__builtin_mul_overflow(b, (__int128_t)rule.q, &right) &&
           !__builtin_add_overflow(left, right, result);
}

bool linear_reduce(const LinearBound *a, const LinearBound *b, LinearRule rule, LinearBound *out) {
    if (!rule.divisor || (!rule.p && !rule.q)) return false;
    __int128_t divisor = rule.divisor;
    for (unsigned j = 0; j < LINEAR_VARIABLES; ++j) {
        __int128_t value;
        if (!sum(a->coefficient[j], b->coefficient[j], rule, &value) || value % divisor) return false;
        value /= divisor;
        if (value < INT64_MIN || value > INT64_MAX) return false;
        out->coefficient[j] = (int64_t)value;
    }
    __int128_t limit;
    if (!sum(a->limit, b->limit, rule, &limit)) return false;
    out->limit = limit / divisor - (limit % divisor < 0);
    return true;
}

bool linear_check(const LinearBound *inputs, unsigned count, const LinearProof *proof,
                  LinearBound rows[LINEAR_CAPACITY], unsigned *budget) {
    if (!count || count > LINEAR_INPUTS || proof->count > LINEAR_CAPACITY - count ||
        proof->result >= count + proof->count || *budget < proof->count + 1) return false;
    *budget -= proof->count + 1;
    for (unsigned j = 0; j < count; ++j) rows[j] = inputs[j];
    for (unsigned j = 0; j < proof->count; ++j) {
        LinearRule rule = proof->steps[j];
        unsigned dest = count + j;
        if (rule.left >= dest || rule.right >= dest ||
            !linear_reduce(&rows[rule.left], &rows[rule.right], rule, &rows[dest])) return false;
    }
    const LinearBound *result = &rows[proof->result];
    if (result->limit >= 0) return false;
    for (unsigned j = 0; j < LINEAR_VARIABLES; ++j)
        if (result->coefficient[j]) return false;
    return true;
}
