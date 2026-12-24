#include "runtime.h"

#define CHECK_PREFIX(x) do { \
    if (__builtin_add_overflow(prefix, x, &prefix)) { failure(s, P_OVERFLOW); return (ScalarNumber){.reason = P_OVERFLOW}; } \
} while (0)

#define NO_CHECK(x) ((void)0)
#define INTEGER_RESULT(x) normalize(type, (uint64_t)(x))
#define REAL_RESULT(x) bits_real(x)

#define ADD_LANE(lane, check, sum, index) do { \
    lane x; \
    __builtin_memcpy(&x, p + (index) * sizeof(lane), sizeof(x)); \
    check(x); \
    sum += x; \
} while (0)

#define SPLIT_SUM(name, lane, accumulator, check, result) \
ScalarNumber rt_split4_##name(State *s, const unsigned char *p, size_t n, unsigned info) { \
    (void)s; \
    Type type = element(info & 255); \
    (void)type; \
    accumulator a = 0, b = 0, c = 0, d = 0; \
    lane prefix = 0; \
    (void)prefix; \
    for (; n > 4; n -= 4) { \
        ADD_LANE(lane, check, a, 0); \
        ADD_LANE(lane, check, b, 1); \
        ADD_LANE(lane, check, c, 2); \
        ADD_LANE(lane, check, d, 3); \
        p += 4 * sizeof(lane); \
    } \
    if (n >= 1) ADD_LANE(lane, check, a, 0); \
    if (n >= 2) ADD_LANE(lane, check, b, 1); \
    if (n >= 3) ADD_LANE(lane, check, c, 2); \
    if (n >= 4) ADD_LANE(lane, check, d, 3); \
    return (ScalarNumber){.bits = result(a + b + c + d)}; \
} \
ScalarNumber rt_split_##name(State *s, const unsigned char *p, size_t n, unsigned info) { \
    unsigned count = info >> 16; \
    if (!count || count > MAX_SPLIT) { failure(s, P_ASSERT); return (ScalarNumber){.reason = P_ASSERT}; } \
    Type type = element(info & 255); \
    (void)type; \
    accumulator partial[MAX_SPLIT] = {0}; \
    lane prefix = 0; \
    (void)prefix; \
    unsigned j = 0; \
    for (size_t i = n; i > 0; --i) { \
        ADD_LANE(lane, check, partial[j], 0); \
        if (i > 1) p += sizeof(lane); \
        if (++j == count) j = 0; \
    } \
    for (j = 1; j < count; ++j) partial[0] += partial[j]; \
    return (ScalarNumber){.bits = result(partial[0])}; \
}

SPLIT_SUM(i8, int8_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(u8, uint8_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(i16, int16_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(u16, uint16_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(i32, int32_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(u32, uint32_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(i64, int64_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(u64, uint64_t, uint64_t, CHECK_PREFIX, INTEGER_RESULT)
SPLIT_SUM(wrap8, uint8_t, uint64_t, NO_CHECK, INTEGER_RESULT)
SPLIT_SUM(wrap16, uint16_t, uint64_t, NO_CHECK, INTEGER_RESULT)
SPLIT_SUM(wrap32, uint32_t, uint64_t, NO_CHECK, INTEGER_RESULT)
SPLIT_SUM(wrap64, uint64_t, uint64_t, NO_CHECK, INTEGER_RESULT)
SPLIT_SUM(f32, float, float, NO_CHECK, REAL_RESULT)
SPLIT_SUM(f64, double, double, NO_CHECK, REAL_RESULT)
