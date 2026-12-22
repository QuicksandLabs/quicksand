#include "runtime.h"
#include "cpu.h"
#include <immintrin.h>

#define AVX2(name) __attribute__((target("avx2"), section(".text.avx2." #name), noinline))

#define MODULAR_SUM(name, lane, bytes, target) \
static target uint64_t name(const unsigned char *in, size_t n) { \
    typedef lane Vector __attribute__((vector_size(bytes))); \
    enum { LANES = bytes / sizeof(lane) }; \
    Vector a = {0}, b = {0}, c = {0}, d = {0}; \
    while (n >= 4 * LANES) { \
        Vector x, y, z, w; \
        __builtin_memcpy(&x, in, bytes); \
        __builtin_memcpy(&y, in + bytes, bytes); \
        __builtin_memcpy(&z, in + 2 * bytes, bytes); \
        __builtin_memcpy(&w, in + 3 * bytes, bytes); \
        a += x; \
        b += y; \
        c += z; \
        d += w; \
        in += 4 * bytes; \
        n -= 4 * LANES; \
    } \
    a = (a + b) + (c + d); \
    while (n >= LANES) { \
        Vector chunk; \
        __builtin_memcpy(&chunk, in, bytes); \
        a += chunk; \
        in += bytes; \
        n -= LANES; \
    } \
    uint64_t result = 0; \
    for (unsigned i = 0; i < LANES; ++i) result += a[i]; \
    for (size_t i = 0; i < n; ++i) { \
        lane x; \
        __builtin_memcpy(&x, in + i * sizeof(lane), sizeof(lane)); \
        result += x; \
    } \
    return result; \
}

MODULAR_SUM(sum8, uint8_t, 16, )
MODULAR_SUM(sum16, uint16_t, 16, )
MODULAR_SUM(sum32, uint32_t, 16, )
MODULAR_SUM(sum64, uint64_t, 16, )
MODULAR_SUM(wide8, uint8_t, 32, AVX2(wide8))
MODULAR_SUM(wide16, uint16_t, 32, AVX2(wide16))
MODULAR_SUM(wide32, uint32_t, 32, AVX2(wide32))
MODULAR_SUM(wide64, uint64_t, 32, AVX2(wide64))

#ifdef QS_CPU
#define WIDE(s) ((void)(s), QS_CPU >= 3)
#else
#define WIDE(s) ((s)->cpu >= 3)
#endif

#define WRAPPING_SUM(bits, lane) \
static inline __attribute__((always_inline)) int wrap##bits(Value *dst, Value *v, Type type, bool wide) { \
    size_t n = (size_t)v->length; \
    const unsigned char *p = data(*v); \
    uint64_t sum = 0; \
    if (v->stride == sizeof(lane)) { \
        sum = wide && n >= WIDE_SUM_BYTES / sizeof(lane) ? wide##bits(p, n) : sum##bits(p, n); \
    } else { \
        for (int64_t i = 0; i < v->length; ++i) { \
            lane x; \
            __builtin_memcpy(&x, p + i * v->stride, sizeof(x)); \
            sum += x; \
        } \
    } \
    replace(dst, number(normalize(type, sum))); \
    return OK; \
} \
int rt_wrap##bits(State *s, Value *dst, Value *v, Value *unused, unsigned info) { \
    (void)unused; \
    return wrap##bits(dst, v, element(info), WIDE(s)); \
} \
int rt_narrow##bits(State *s, Value *dst, Value *v, Value *unused, unsigned info) { \
    (void)s; \
    (void)unused; \
    return wrap##bits(dst, v, element(info), false); \
}

#define PACKED_WRAPPING_SUM(bits, lane) \
uint64_t rt_wrap_packed##bits(State *s, const unsigned char *p, size_t count, unsigned info) { \
    uint64_t sum = WIDE(s) && count >= WIDE_SUM_BYTES / sizeof(lane) ? \
                   wide##bits(p, count) : sum##bits(p, count); \
    return normalize(element(info), sum); \
} \
uint64_t rt_narrow_packed##bits(State *s, const unsigned char *p, size_t count, unsigned info) { \
    (void)s; \
    return normalize(element(info), sum##bits(p, count)); \
}

#define STRIDED_WRAPPING_SUM(bits, lane) \
uint64_t rt_wrap_strided##bits(State *s, const unsigned char *p, size_t count, unsigned info, int32_t stride) { \
    (void)s; \
    uint64_t sum = 0; \
    for (size_t i = 0; i < count; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + (int64_t)i * stride, sizeof(x)); \
        sum += x; \
    } \
    return normalize(element(info), sum); \
}

STRIDED_WRAPPING_SUM(8, uint8_t)
STRIDED_WRAPPING_SUM(16, uint16_t)
STRIDED_WRAPPING_SUM(32, uint32_t)
STRIDED_WRAPPING_SUM(64, uint64_t)

PACKED_WRAPPING_SUM(8, uint8_t)
PACKED_WRAPPING_SUM(16, uint16_t)
PACKED_WRAPPING_SUM(32, uint32_t)
PACKED_WRAPPING_SUM(64, uint64_t)

WRAPPING_SUM(8, uint8_t)
WRAPPING_SUM(16, uint16_t)
WRAPPING_SUM(32, uint32_t)
WRAPPING_SUM(64, uint64_t)

#define CHECKED_SUM(name, lane) \
int rt_sum_##name(State *s, Value *dst, Value *v) { \
    const unsigned char *p = data(*v); \
    lane sum = 0; \
    for (int64_t i = 0; i < v->length; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + i * v->stride, sizeof(x)); \
        if (__builtin_add_overflow(sum, x, &sum)) return failure(s, P_OVERFLOW); \
    } \
    replace(dst, number((uint64_t)sum)); \
    return OK; \
}

#define PACKED_CHECKED_SUM(name, lane) \
ScalarNumber rt_sum_packed_##name(State *s, const unsigned char *p, size_t count) { \
    lane sum = 0; \
    for (size_t i = 0; i < count; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + i * sizeof(x), sizeof(x)); \
        if (__builtin_add_overflow(sum, x, &sum)) { \
            failure(s, P_OVERFLOW); \
            return (ScalarNumber){.reason = P_OVERFLOW}; \
        } \
    } \
    return (ScalarNumber){.bits = (uint64_t)sum}; \
}

#define STRIDED_CHECKED_SUM(name, lane) \
ScalarNumber rt_sum_strided_##name(State *s, const unsigned char *p, size_t count, int32_t stride) { \
    lane sum = 0; \
    for (size_t i = 0; i < count; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + (int64_t)i * stride, sizeof(x)); \
        if (__builtin_add_overflow(sum, x, &sum)) { \
            failure(s, P_OVERFLOW); \
            return (ScalarNumber){.reason = P_OVERFLOW}; \
        } \
    } \
    return (ScalarNumber){.bits = (uint64_t)sum}; \
}

STRIDED_CHECKED_SUM(i8, int8_t)
STRIDED_CHECKED_SUM(u8, uint8_t)
STRIDED_CHECKED_SUM(i16, int16_t)
STRIDED_CHECKED_SUM(u16, uint16_t)
STRIDED_CHECKED_SUM(i32, int32_t)
STRIDED_CHECKED_SUM(u32, uint32_t)
STRIDED_CHECKED_SUM(i64, int64_t)
STRIDED_CHECKED_SUM(u64, uint64_t)

PACKED_CHECKED_SUM(i8, int8_t)
PACKED_CHECKED_SUM(u8, uint8_t)
PACKED_CHECKED_SUM(i16, int16_t)
PACKED_CHECKED_SUM(u16, uint16_t)
PACKED_CHECKED_SUM(i32, int32_t)
PACKED_CHECKED_SUM(u32, uint32_t)
PACKED_CHECKED_SUM(i64, int64_t)
PACKED_CHECKED_SUM(u64, uint64_t)

CHECKED_SUM(i8, int8_t)
CHECKED_SUM(u8, uint8_t)
CHECKED_SUM(i16, int16_t)
CHECKED_SUM(u16, uint16_t)
CHECKED_SUM(i32, int32_t)
CHECKED_SUM(u32, uint32_t)
CHECKED_SUM(i64, int64_t)
CHECKED_SUM(u64, uint64_t)

#define FLOAT_SUM(name, lane) \
int rt_sum_##name(State *s, Value *dst, Value *v) { \
    (void)s; \
    const unsigned char *p = data(*v); \
    lane sum = 0; \
    for (int64_t i = 0; i < v->length; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + i * v->stride, sizeof(x)); \
        sum += x; \
    } \
    replace(dst, number(bits_real(sum))); \
    return OK; \
}

#define PACKED_FLOAT_SUM(name, lane) \
ScalarNumber rt_sum_packed_##name(State *s, const unsigned char *p, size_t count) { \
    (void)s; \
    lane sum = 0; \
    for (size_t i = 0; i < count; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + i * sizeof(x), sizeof(x)); \
        sum += x; \
    } \
    return (ScalarNumber){.bits = bits_real(sum)}; \
}

#define STRIDED_FLOAT_SUM(name, lane) \
ScalarNumber rt_sum_strided_##name(State *s, const unsigned char *p, size_t count, int32_t stride) { \
    (void)s; \
    lane sum = 0; \
    for (size_t i = 0; i < count; ++i) { \
        lane x; \
        __builtin_memcpy(&x, p + (int64_t)i * stride, sizeof(x)); \
        sum += x; \
    } \
    return (ScalarNumber){.bits = bits_real(sum)}; \
}

STRIDED_FLOAT_SUM(f32, float)
STRIDED_FLOAT_SUM(f64, double)

PACKED_FLOAT_SUM(f32, float)
PACKED_FLOAT_SUM(f64, double)

FLOAT_SUM(f32, float)
FLOAT_SUM(f64, double)

static AVX2(wide_find) size_t wide_find(const unsigned char *p, size_t n, unsigned char byte) {
    __m256i needle = _mm256_set1_epi8((char)byte);
    size_t i = 0;
    for (; n - i >= 32; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(p + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(x, needle));
        if (mask) return i + (unsigned)__builtin_ctz(mask);
    }
    while (i < n && p[i] != byte) ++i;
    return i;
}

size_t find_byte_baseline(const unsigned char *p, size_t n, unsigned char byte) {
    __m128i needle = _mm_set1_epi8((char)byte);
    size_t i = 0;
    for (; n - i >= 16; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(p + i));
        unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, needle));
        if (mask) return i + (unsigned)__builtin_ctz(mask);
    }
    while (i < n && p[i] != byte) ++i;
    return i;
}

size_t find_byte(unsigned cpu, const unsigned char *p, size_t n, unsigned char byte) {
#ifdef QS_CPU
    cpu = QS_CPU;
#endif
    if (cpu >= 3 && n >= WIDE_FIND_BYTES) return wide_find(p, n, byte);
    return find_byte_baseline(p, n, byte);
}

size_t find_byte_target(const unsigned char *p, size_t n, unsigned char byte) {
    return find_byte(3, p, n, byte);
}

static size_t count_tail(const unsigned char *p, size_t n, unsigned char byte) {
    size_t count = 0;
    for (size_t i = 0; i < n; ++i) count += p[i] == byte;
    return count;
}

size_t count_byte_baseline(const unsigned char *p, size_t n, unsigned char byte) {
    if (n < 16) return count_tail(p, n, byte);
    __m128i needle = _mm_set1_epi8((char)byte);
    __m128i zero = _mm_setzero_si128();
    __m128i sum = zero;
    while (n >= 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)p);
        __m128i matches = _mm_sub_epi8(zero, _mm_cmpeq_epi8(x, needle));
        sum = _mm_add_epi64(sum, _mm_sad_epu8(matches, zero));
        p += 16;
        n -= 16;
    }
    __m128i both = _mm_add_epi64(sum, _mm_srli_si128(sum, 8));
    return (size_t)_mm_cvtsi128_si64(both) + count_tail(p, n, byte);
}

#if !defined(QS_CPU) || QS_CPU >= 3
static AVX2(wide_count) size_t wide_count(const unsigned char *p, size_t n, unsigned char byte) {
    __m256i needle = _mm256_set1_epi8((char)byte);
    __m256i zero = _mm256_setzero_si256();
    __m256i sum = zero;
    while (n >= 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)p);
        __m256i matches = _mm256_sub_epi8(zero, _mm256_cmpeq_epi8(x, needle));
        sum = _mm256_add_epi64(sum, _mm256_sad_epu8(matches, zero));
        p += 32;
        n -= 32;
    }
    __m128i halves = _mm_add_epi64(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1));
    __m128i both = _mm_add_epi64(halves, _mm_srli_si128(halves, 8));
    return (size_t)_mm_cvtsi128_si64(both) + count_byte_baseline(p, n, byte);
}
#endif

size_t count_byte_target(const unsigned char *p, size_t n, unsigned char byte) {
#if !defined(QS_CPU) || QS_CPU >= 3
    if (n >= WIDE_FIND_BYTES) return wide_count(p, n, byte);
#endif
    return count_byte_baseline(p, n, byte);
}

int compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    size_t i = 0;
    for (; n - i >= 16; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(a + i));
        __m128i y = _mm_loadu_si128((const __m128i *)(const void *)(b + i));
        unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, y));
        if (mask != 65535) {
            i += (unsigned)__builtin_ctz(~mask);
            return (a[i] > b[i]) - (a[i] < b[i]);
        }
    }
    for (; i < n; ++i)
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

size_t ascii_span(const unsigned char *p, size_t n) {
    size_t i = 0;
    for (; n - i >= 16; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(p + i));
        unsigned mask = (unsigned)_mm_movemask_epi8(x);
        if (mask) return i + (unsigned)__builtin_ctz(mask);
    }
    while (i < n && p[i] < 128) ++i;
    return i;
}

#if !defined(QS_CPU) || QS_CPU >= 3
static AVX2(wide_compare) int wide_compare(const unsigned char *a, const unsigned char *b, size_t n) {
    size_t i = 0;
    for (; n - i >= 32; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(a + i));
        __m256i y = _mm256_loadu_si256((const __m256i *)(const void *)(b + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(x, y));
        if (mask != UINT32_MAX) {
            i += (unsigned)__builtin_ctz(~mask);
            return a[i] > b[i] ? 1 : -1;
        }
    }
    return compare_bytes(a + i, b + i, n - i);
}

static AVX2(wide_ascii) size_t wide_ascii(const unsigned char *p, size_t n) {
    size_t i = 0;
    for (; n - i >= 32; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(p + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(x);
        if (mask) return i + (unsigned)__builtin_ctz(mask);
    }
    return i + ascii_span(p + i, n - i);
}
#endif

int compare_bytes_target(const unsigned char *a, const unsigned char *b, size_t n) {
#if !defined(QS_CPU) || QS_CPU >= 3
    if (n >= WIDE_COMPARE_BYTES) return wide_compare(a, b, n);
#endif
    return compare_bytes(a, b, n);
}

size_t ascii_span_target(const unsigned char *p, size_t n) {
#if !defined(QS_CPU) || QS_CPU >= 3
    if (n >= WIDE_VALIDATE_BYTES) return wide_ascii(p, n);
#endif
    return ascii_span(p, n);
}

#define GUARDED(name) __attribute__((section(".text.guarded." #name), noinline))

GUARDED(select_find) FindByte select_find(State *s) {
    return s->facilities & CPU_HAS_AVX2 ? find_byte_target : find_byte_baseline;
}

GUARDED(select_count) CountByte select_count(State *s) {
    return s->facilities & CPU_HAS_AVX2 ? count_byte_target : count_byte_baseline;
}

GUARDED(select_compare) CompareBytes select_compare(State *s) {
    return s->facilities & CPU_HAS_AVX2 ? compare_bytes_target : compare_bytes;
}

GUARDED(select_ascii) AsciiSpan select_ascii(State *s) {
    return s->facilities & CPU_HAS_AVX2 ? ascii_span_target : ascii_span;
}
