#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list_sort.c"

#ifndef HEADER_SORT_WIDTH
#define HEADER_SORT_WIDTH 1
#endif
extern unsigned nondet_unsigned(void);

int compare_bytes(const unsigned char *a, const unsigned char *b, size_t n) {
    for (size_t j = 0; j < n; ++j)
        if (a[j] != b[j]) return a[j] < b[j] ? -1 : 1;
    return 0;
}

#if HEADER_SORT_WIDTH == 1
typedef uint8_t Unit;
#else
typedef uint16_t Unit;
#endif

struct Header { size_t length; Unit chars[2]; };

static bool ordered(const struct Header *a, const struct Header *b) {
    size_t common = a->length < b->length ? a->length : b->length;
    for (size_t j = 0; j < common; ++j)
        if (a->chars[j] != b->chars[j]) return a->chars[j] < b->chars[j];
    return a->length <= b->length;
}

int main(void) {
    _Alignas(uintptr_t) unsigned char storage[sizeof(Allocation) + 3 * sizeof(uintptr_t)] = {0};
    struct Header texts[3];
    _Static_assert(offsetof(struct Header, chars) == TEXT_PREFIX, "native string header");
    PackedList list = {.allocation = (Allocation *)(void *)storage, .length = nondet_unsigned() % 4};
    list.allocation->references = 43;
    size_t n = list.length;
    for (unsigned j = 0; j < 3; ++j) {
        texts[j].length = nondet_unsigned() % 3;
        for (unsigned k = 0; k < 2; ++k) texts[j].chars[k] = (Unit)nondet_unsigned();
        header_cells(list)[j] = (unsigned char *)&texts[j];
    }
#if HEADER_SORT_WIDTH == 1
    byte_header_insertion(header_cells(list), list.length);
#else
    wide_header_insertion(header_cells(list), list.length);
#endif
    assert(list.allocation == (Allocation *)(void *)storage && list.length == n);
    assert(list.allocation->references == 43);
    bool seen[3] = {0};
    for (size_t j = 0; j < n; ++j) {
        size_t k = 0;
        while (k < n && header_cell(list, j) != (unsigned char *)&texts[k]) ++k;
        assert(k < n && !seen[k]);
        seen[k] = true;
        if (j) assert(ordered((const struct Header *)header_cell(list, j-1),
                              (const struct Header *)header_cell(list, j)));
    }
    return 0;
}
