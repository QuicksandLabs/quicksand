#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list_search.c"

#ifndef HEADER_SEARCH_WIDTH
#define HEADER_SEARCH_WIDTH 1
#endif

extern unsigned nondet_unsigned(void);
static Reason failure_reason;

int rt_fail_code(State *s, Reason problem) {
    (void)s;
    assert(problem == R_ABSENT);
    failure_reason = problem;
    return NONE;
}

int compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    for (size_t j = 0; j < n; ++j)
        if (a[j] != b[j]) return a[j] < b[j] ? -1 : 1;
    return 0;
}

int main(void) {
    _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 2 * sizeof(uintptr_t)] = {0};
    struct Header { size_t length; unsigned char chars[2 * HEADER_SEARCH_WIDTH]; } headers[2];
    _Static_assert(offsetof(struct Header, chars) == TEXT_PREFIX, "native string header");
    unsigned char query[2 * HEADER_SEARCH_WIDTH];
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = nondet_unsigned() % 3};
    list.allocation->references = 37;
    size_t length = nondet_unsigned() % 3;
    for (unsigned j = 0; j < sizeof(query); ++j) query[j] = (unsigned char)nondet_unsigned();
    for (unsigned j = 0; j < 2; ++j) {
        headers[j].length = nondet_unsigned() % 3;
        for (unsigned k = 0; k < sizeof(query); ++k) headers[j].chars[k] = (unsigned char)nondet_unsigned();
        header_cells(list)[j] = (unsigned char *)&headers[j];
    }
    uint64_t count = 0;
    int64_t first = -1;
    for (size_t j = 0; j < list.length; ++j) {
        bool same = headers[j].length == length;
        for (size_t k = 0; k < length * HEADER_SEARCH_WIDTH; ++k)
            same &= headers[j].chars[k] == query[k];
        if (same) {
            if (first < 0) first = (int64_t)j;
            ++count;
        }
    }
#if HEADER_SEARCH_WIDTH == 1
    ScalarNumber found = rt_find_header_list_span(NULL, &list, query, length);
    assert(rt_count_header_list_span(NULL, &list, query, length) == count);
    assert(rt_contains_header_list_span(NULL, &list, query, length, 0) == (count != 0));
    assert(rt_contains_header_list_span(NULL, &list, query, length, 1u << 16) == (count == 0));
#else
    ScalarNumber found = rt_find_header_list_span16(NULL, &list, query, length);
    assert(rt_count_header_list_span16(NULL, &list, query, length) == count);
    assert(rt_contains_header_list_span16(NULL, &list, query, length, 0) == (count != 0));
    assert(rt_contains_header_list_span16(NULL, &list, query, length, 1u << 16) == (count == 0));
#endif
    if (first < 0) assert(found.reason == R_ABSENT && failure_reason == R_ABSENT);
    else assert(!found.reason && !failure_reason && found.bits == (uint64_t)first);
    assert(list.allocation->references == 37);
    return 0;
}
