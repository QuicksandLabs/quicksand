#ifndef QS_ORDER_CELLS_H
#define QS_ORDER_CELLS_H

enum { INSERTION_LIMIT = 24 };

#define SWAP(T, a, b) do { T tmp = (a); (a) = (b); (b) = tmp; } while (0)

#define ORDER_INSERTION(name, T, less) \
static inline __attribute__((always_inline)) void name##_insertion(T *p, size_t n) { \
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

#define ORDER(name, T, less) \
ORDER_INSERTION(name, T, less) \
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
    name##_insertion(p, n); \
}

static unsigned depth_limit(size_t count) {
    return 2 * (63u - (unsigned)__builtin_clzll(count));
}

#endif
