#include "runtime.h"
#include "text_join_copy.h"
#include "text_lines.h"
#include "text_view_list_layout.h"

_Static_assert(sizeof(TextBytes) == VIEW_LIST_CELL, "borrowed view cells");

static inline __attribute__((always_inline)) TextBytes borrowed_view_cell(const Allocation *array, size_t index) {
    TextBytes part;
    __builtin_memcpy(&part, array->data + borrowed_view_list_payload(index), sizeof(part));
    return part;
}

static bool append_borrowed_part(State *s, PackedList *out, TextSpan source, int64_t start, int64_t length) {
    size_t needed = out->length + 1;
    if (needed > MAX_LENGTH) goto failed;
    Allocation *array = out->allocation;
    size_t required = borrowed_view_list_payload(needed);
    if (!array || required > payload_bytes(array)) {
        size_t capacity = 2 * out->length;
        size_t available = available_heap(s);
        bool remap = array && !s->region && direct_block(array);
        if (remap) available += allocated_bytes(array);
        if (capacity < needed || capacity > MAX_LENGTH ||
            block_bytes(borrowed_view_list_payload(capacity)) > available)
            capacity = needed;
        size_t bytes = borrowed_view_list_payload(capacity);
        Allocation *fresh = remap ? grow_unique_direct(s, array, bytes) : acquire_unique(s, bytes);
        if (!fresh) goto failed;
        if (!remap && array) {
            move_bytes(fresh->data, array->data, borrowed_view_list_payload(out->length));
            release_unique_packed((PackedList){.allocation = array});
        }
        out->allocation = array = fresh;
    }
    TextBytes part = {.address = (uintptr_t)source.base, .length = (size_t)length};
    if (length) part.address = (uintptr_t)(source.base + view_part_byte_offset((size_t)start, (size_t)source.stride));
    __builtin_memcpy(array->data + borrowed_view_list_payload(out->length), &part, sizeof(part));
    out->length = needed;
    return true;
failed:
    release_unique_packed(*out);
    failure(s, E_MEMORY);
    return false;
}

static TextSpan header_span(const unsigned char *header, bool wide) {
    return (TextSpan){header ? header + TEXT_PREFIX : NULL, (int64_t)whole_text_length(header), wide ? 2 : 1};
}

static int split_borrowed_views(State *s, PackedList *dst, TextSpan source, const Pattern *pattern, int64_t limit) {
    int64_t start = 0;
    PackedList out = {0};
    while (limit && start < source.length) {
        int64_t at = find_span(pattern, source, start, pattern->wide);
        if (at < 0) break;
        if (!append_borrowed_part(s, &out, source, start, at - start)) return ERROR;
        if (limit > 0) --limit;
        start = at + pattern->needle.length;
    }
    if (!append_borrowed_part(s, &out, source, start, source.length - start)) return ERROR;
    *dst = out;
    return OK;
}

/* Literal-derived spans and compiler-proven local loans both carry
 * a final pointer/count. No source allocation reference is needed. */
static inline TextSpan borrowed_source_span(const TextBytes *span, bool wide) {
    return (TextSpan){(const unsigned char *)span->address, (int64_t)span->length, wide ? 2 : 1};
}

#define SPLIT_SOURCE(name, type, span, scan, wide, unique) \
int name(State *s, PackedList *dst, const type *source, const unsigned char *separator, size_t length, int64_t limit) { \
    if (!length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern((TextSpan){separator, (int64_t)length, wide ? 2 : 1}, scan, wide); \
    PackedList out; \
    int status = split_borrowed_views(s, &out, span, &pattern, limit); \
    if (status) return status; \
    if (unique) release_unique_packed(*dst); \
    else { if (out.allocation) out.allocation->references = 1; release_packed(*dst); } \
    *dst = out; \
    return OK; \
}
#define BORROW_SPLIT(suffix, scan, wide) \
    SPLIT_SOURCE(rt_split_borrowed_view_list_header##suffix, unsigned char, header_span(source, wide), scan, wide, false) \
    SPLIT_SOURCE(rt_split_unique_view_list_header##suffix, unsigned char, header_span(source, wide), scan, wide, true) \
    SPLIT_SOURCE(rt_split_borrowed_view_list_span##suffix, TextBytes, borrowed_source_span(source, wide), scan, wide, false) \
    SPLIT_SOURCE(rt_split_unique_view_list_span##suffix, TextBytes, borrowed_source_span(source, wide), scan, wide, true)
BORROW_SPLIT(, find_byte_baseline, false)
BORROW_SPLIT(_target, find_byte_target, false)
BORROW_SPLIT(_auto, select_find(s), false)
BORROW_SPLIT(16, NULL, true)
#undef BORROW_SPLIT
#undef SPLIT_SOURCE

static int lines_borrowed_views(State *s, PackedList *dst, TextSpan source, bool wide, LineBreak find) {
    PackedList out = {0};
    for (int64_t start = 0; start < source.length;) {
        int64_t at = start;
        unsigned width = find(source, &at);
        if (!append_borrowed_part(s, &out, source, start, at - start)) return ERROR;
        start = at + width;
        if (start < source.length && width == 1 && span_unit(wide, source, at) == '\r' && span_unit(wide, source, start) == '\n') ++start;
    }
    *dst = out;
    return OK;
}

#define LINES_SOURCE(name, type, span, wide, find, unique) \
int name(State *s, PackedList *dst, const type *source) { \
    PackedList out; \
    int status = lines_borrowed_views(s, &out, span, wide, find); \
    if (status) return status; \
    if (unique) release_unique_packed(*dst); \
    else { if (out.allocation) out.allocation->references = 1; release_packed(*dst); } \
    *dst = out; \
    return OK; \
}
#define BORROW_LINES(suffix, wide, find) \
    LINES_SOURCE(rt_lines_borrowed_view_list_header##suffix, unsigned char, header_span(source, wide), wide, find, false) \
    LINES_SOURCE(rt_lines_unique_view_list_header##suffix, unsigned char, header_span(source, wide), wide, find, true) \
    LINES_SOURCE(rt_lines_borrowed_view_list_span##suffix, TextBytes, borrowed_source_span(source, wide), wide, find, false) \
    LINES_SOURCE(rt_lines_unique_view_list_span##suffix, TextBytes, borrowed_source_span(source, wide), wide, find, true)
BORROW_LINES(, false, byte_line)
BORROW_LINES(8, false, utf8_line)
BORROW_LINES(16, true, utf16_line)
#undef BORROW_LINES
#undef LINES_SOURCE

int rt_get_borrowed_view_span(State *s, TextBytes *dst, const PackedList *list, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    *dst = borrowed_view_cell(list->allocation, (size_t)pos);
    return OK;
}

static inline __attribute__((always_inline)) int join_borrowed_views(State *s, unsigned char **dst, const PackedList *list,
                               const unsigned char *separator, size_t separator_length, bool wide, bool unique) {
    size_t length = 0, count = list->length;
    const Allocation *array = list->allocation;
    if (count > 1 && separator_length > MAX_LENGTH) return failure(s, E_MEMORY);
    if (count) length = borrowed_view_cell(array, 0).length;
    for (size_t j = 1; j < count; ++j) {
        length = view_join_length(length, borrowed_view_cell(array, j).length, separator_length);
        if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    }
    size_t width = wide ? 2 : 1, bytes;
    if (!checked_text_storage(length, width, &bytes)) return failure(s, E_MEMORY);
    Allocation *owner = unique ? acquire_unique(s, bytes) : acquire(s, bytes);
    if (!owner) return failure(s, E_MEMORY);
    unsigned char *out = owner->data, *p = whole_text_chars(out);
    for (size_t j = 0; j < count; ++j) {
        if (j) {
            copy_join_piece(p, separator, separator_length * width);
            p += separator_length * width;
        }
        TextBytes part = borrowed_view_cell(array, j);
        copy_join_piece(p, (const unsigned char *)part.address, part.length * width);
        p += part.length * width;
    }
    __builtin_memcpy(out, &length, TEXT_PREFIX);
    if (wide) store_unit16(p, 0);
    else *p = 0;
    release_whole_text_selected(*dst, unique);
    *dst = out;
    return OK;
}

int rt_join_borrowed_view_list_header(State *s, unsigned char **dst, const PackedList *list,
                                       const unsigned char *separator, size_t length) {
    return join_borrowed_views(s, dst, list, separator, length, false, false);
}

int rt_join_borrowed_view_list_header16(State *s, unsigned char **dst, const PackedList *list,
                                         const unsigned char *separator, size_t length) {
    return join_borrowed_views(s, dst, list, separator, length, true, false);
}

int rt_join_unique_borrowed_view_list_header(State *s, unsigned char **dst, const PackedList *list,
                                              const unsigned char *separator, size_t length) {
    return join_borrowed_views(s, dst, list, separator, length, false, true);
}

int rt_join_unique_borrowed_view_list_header16(State *s, unsigned char **dst, const PackedList *list,
                                                const unsigned char *separator, size_t length) {
    return join_borrowed_views(s, dst, list, separator, length, true, true);
}
