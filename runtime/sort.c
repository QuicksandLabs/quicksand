#include "runtime.h"

typedef uint16_t Word __attribute__((may_alias));
typedef uint32_t Dword __attribute__((may_alias));
typedef uint64_t Qword __attribute__((may_alias));

enum { INSERTION_LIMIT = 24 };

#define SWAP(T, a, b) do { T tmp = (a); (a) = (b); (b) = tmp; } while (0)

#define REVERSE(T) do { \
    T *p = (T *)(void *)data(v); \
    for (size_t i = 0; i < n / 2; ++i) SWAP(T, p[i], p[n - 1 - i]); \
} while (0)

void reverse_elements(Value v) {
    size_t n = (size_t)v.length;
    switch (v.stride) {
    case 1: REVERSE(uint8_t); break;
    case 2: REVERSE(Word); break;
    case 4: REVERSE(Dword); break;
    case 8: REVERSE(Qword); break;
    default: REVERSE(Value); break;
    }
}

#define LESS(a, b) ((a) < (b))
#define WIDE_LESS(a, b) (compare_value(UTF16, (a), (b)) < 0)
#define TEXT_LESS(a, b) (compare_value(STR, (a), (b)) < 0)

#define ORDER(name, T, less) \
static void name##_sift(T *p, size_t root, size_t n) { \
    T key = p[root]; \
    while (2 * root + 1 < n) { \
        size_t child = 2 * root + 1; \
        if (child + 1 < n && less(p[child], p[child + 1])) ++child; \
        if (!less(key, p[child])) break; \
        p[root] = p[child]; \
        root = child; \
    } \
    p[root] = key; \
} \
static void name##_sort(T *p, size_t n, unsigned depth) { \
    while (n > INSERTION_LIMIT) { \
        if (!depth--) { \
            for (size_t i = n / 2; i; --i) name##_sift(p, i - 1, n); \
            while (--n) { \
                SWAP(T, p[0], p[n]); \
                name##_sift(p, 0, n); \
            } \
            return; \
        } \
        T a = p[0], b = p[n / 2], c = p[n - 1]; \
        if (less(b, a)) SWAP(T, a, b); \
        if (less(c, b)) b = less(c, a) ? a : c; \
        size_t left = 0, i = 0, right = n; \
        while (i < right) { \
            if (less(p[i], b)) { \
                SWAP(T, p[i], p[left]); \
                ++left; \
                ++i; \
            } else if (less(b, p[i])) { \
                --right; \
                SWAP(T, p[i], p[right]); \
            } else ++i; \
        } \
        if (left < n - right) { \
            name##_sort(p, left, depth); \
            p += right; \
            n -= right; \
        } else { \
            name##_sort(p + right, n - right, depth); \
            n = left; \
        } \
    } \
    for (size_t i = 1; i < n; ++i) { \
        T x = p[i]; \
        size_t j = i; \
        while (j && less(x, p[j - 1])) { \
            p[j] = p[j - 1]; \
            --j; \
        } \
        p[j] = x; \
    } \
}

ORDER(word, Word, LESS)
ORDER(dword, Dword, LESS)
ORDER(qword, Qword, LESS)
ORDER(text, Value, TEXT_LESS)
ORDER(wide, Value, WIDE_LESS)

static unsigned depth_limit(size_t count) {
    return 2 * (63u - (unsigned)__builtin_clzll(count));
}

static void sort_bytes(unsigned char *p, size_t n, unsigned sign) {
    if (n <= INSERTION_LIMIT) {
        for (size_t i = 1; i < n; ++i) {
            unsigned char x = p[i];
            size_t j = i;
            while (j && (x ^ sign) < (p[j - 1] ^ sign)) {
                p[j] = p[j - 1];
                --j;
            }
            p[j] = x;
        }
        return;
    }
    uint32_t counts[256] = {0};
    for (size_t i = 0; i < n; ++i) ++counts[p[i]];
    for (unsigned j = 0; j < 256; ++j) {
        unsigned byte = j ^ sign;
        if (counts[byte]) {
            __builtin_memset(p, (int)byte, counts[byte]);
            p += counts[byte];
        }
    }
}

#define RADIX(name, T) \
static void name##_radix(State *s, T *p, size_t n) { \
    size_t i = 1; \
    while (i < n && p[i - 1] <= p[i]) ++i; \
    if (i == n) return; \
    if (i == 1) { \
        while (i < n && p[i - 1] >= p[i]) ++i; \
        if (i == n) { \
            for (i = 0; i < n / 2; ++i) SWAP(T, p[i], p[n - 1 - i]); \
            return; \
        } \
    } \
    Allocation *work = n >= RADIX_LIMIT ? acquire(s, n * sizeof(T)) : NULL; \
    if (!work) { \
        name##_sort(p, n, depth_limit(n)); \
        return; \
    } \
    T *src = p, *dst = (T *)(void *)work->data; \
    for (unsigned shift = 0; shift < 8 * sizeof(T); shift += 8) { \
        uint32_t count[256] = {0}; \
        for (i = 0; i < n; ++i) ++count[(src[i] >> shift) & 255]; \
        if (count[(src[0] >> shift) & 255] == n) continue; \
        uint32_t offset = 0; \
        for (unsigned j = 0; j < 256; ++j) { \
            uint32_t length = count[j]; \
            count[j] = offset; \
            offset += length; \
        } \
        for (i = 0; i < n; ++i) { \
            T x = src[i]; \
            dst[count[(x >> shift) & 255]++] = x; \
        } \
        SWAP(T *, src, dst); \
    } \
    if (src != p) move_bytes(p, src, n * sizeof(T)); \
    reclaim(work); \
}

RADIX(word, Word)
RADIX(dword, Dword)
RADIX(qword, Qword)

#define SORT_NUMBERS(name, T) do { \
    T *p = (T *)(void *)base; \
    T sign = (T)1 << (8 * sizeof(T) - 1); \
    if (floating(type)) { \
        for (size_t i = 0; i < n; ++i) p[i] ^= (p[i] & sign) ? (T)~(T)0 : sign; \
    } else if (!unsigned_type(type)) { \
        for (size_t i = 0; i < n; ++i) p[i] ^= sign; \
    } \
    name##_radix(s, p, n); \
    if (floating(type)) { \
        for (size_t i = 0; i < n; ++i) p[i] ^= (p[i] & sign) ? sign : (T)~(T)0; \
    } else if (!unsigned_type(type)) { \
        for (size_t i = 0; i < n; ++i) p[i] ^= sign; \
    } \
} while (0)

void sort_cells8(State *s, unsigned char *base, size_t n, Type type) {
    (void)s;
    sort_bytes(base, n, (unqualified(type) & ~WRAP) == I8 ? 128 : 0);
}

void sort_cells16(State *s, unsigned char *base, size_t n, Type type) {
    SORT_NUMBERS(word, Word);
}

void sort_cells32(State *s, unsigned char *base, size_t n, Type type) {
    SORT_NUMBERS(dword, Dword);
}

void sort_cells64(State *s, unsigned char *base, size_t n, Type type) {
    SORT_NUMBERS(qword, Qword);
}

#define SORT(name, action) \
int rt_sort##name(State *s, Value *target, Value *a, Value *b, Type list) { \
    (void)a; \
    (void)b; \
    if (target->length < 2) return OK; \
    if (unique(s, target, 0, list)) return ERROR; \
    Type type = element(list); \
    (void)type; \
    Value v = *target; \
    size_t n = (size_t)v.length; \
    action; \
    return OK; \
}

SORT(8, sort_cells8(s, data(v), n, type))
SORT(16, sort_cells16(s, data(v), n, type))
SORT(32, sort_cells32(s, data(v), n, type))
SORT(64, sort_cells64(s, data(v), n, type))
SORT(_text, text_sort(item(v, 0), n, depth_limit(n)))
SORT(_wide, wide_sort(item(v, 0), n, depth_limit(n)))
