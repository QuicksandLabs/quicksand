#include "runtime.h"
#include "text_join_copy.h"
#include "text_lines.h"
#include "text_view_list_layout.h"

_Static_assert(sizeof(TextBytes) == VIEW_LIST_CELL && sizeof(Allocation *) == VIEW_LIST_PREFIX, "text view list payload");

static TextSpan span_of(Value text) {
    return (TextSpan){data(text), text.length};
}

static Allocation *view_list_source(const Allocation *array) {
    Allocation *source;
    __builtin_memcpy(&source, array->data, sizeof(source));
    return source;
}

void release_view_list(TextViewList list) {
    Allocation *array = list.allocation;
    if (!array || !drop_reference(array)) return;
    release((Value){.owner = view_list_source(array)});
    reclaim(array);
}

void release_view_list_frame(const void *slots, size_t count) {
    const unsigned char *p = slots;
    for (size_t i = 0; i < count; ++i, p += sizeof(TextViewList)) {
        TextViewList list;
        __builtin_memcpy(&list, p, sizeof(list));
        release_view_list(list);
    }
}

void rt_drop_view_list(TextViewList *list) {
    release_view_list(*list);
    *list = (TextViewList){0};
}

void rt_copy_view_list(TextViewList *dst, const TextViewList *src) {
    if (dst == src) return;
    TextViewList list = *src;
    retain_reference(list.allocation);
    release_view_list(*dst);
    *dst = list;
}

void rt_move_view_list(TextViewList *dst, TextViewList *src) {
    if (dst == src) return;
    rt_drop_view_list(dst);
    *dst = *src;
    *src = (TextViewList){0};
}

static bool append_view_part(State *s, TextViewList *out, TextSpan source, Allocation *owner,
                             int64_t start, int64_t length, bool wide) {
    size_t needed = out->length + 1;
    if (needed > MAX_LENGTH) goto failed;
    Allocation *array = out->allocation;
    size_t required = view_list_payload(needed);
    if (!array || required > payload_bytes(array)) {
        size_t capacity = 2 * out->length;
        size_t available = available_heap(s);
        bool remap = array && !s->region && direct_block(array);
        if (remap) available += allocated_bytes(array);
        if (capacity < needed || capacity > MAX_LENGTH ||
            block_bytes(view_list_payload(capacity)) > available)
            capacity = needed;
        size_t bytes = view_list_payload(capacity);
        Allocation *fresh = remap ? grow_unique_direct(s, array, bytes) : acquire(s, bytes);
        if (!fresh) goto failed;
        if (!remap) {
            if (array) {
                move_bytes(fresh->data, array->data, view_list_payload(out->length));
                if (drop_reference(array)) reclaim(array);
            } else {
                retain_reference(owner);
                __builtin_memcpy(fresh->data, &owner, sizeof(owner));
            }
        }
        out->allocation = array = fresh;
    }
    TextBytes part = {.address = (uintptr_t)source.base, .length = (size_t)length};
    if (length) part.address = (uintptr_t)(source.base + view_part_byte_offset((size_t)start, wide ? 2u : 1u));
    __builtin_memcpy(array->data + view_list_payload(out->length), &part, sizeof(part));
    out->length = needed;
    return true;
failed:
    release_view_list(*out);
    failure(s, E_MEMORY);
    return false;
}

static int split_view_list(State *s, TextViewList *dst, TextSpan source, Allocation *owner,
                           const Pattern *pattern, int64_t limit, bool wide) {
    int64_t start = 0;
    TextViewList out = {0};
    while (limit && start < source.length) {
        int64_t at = find_span(pattern, source, start, wide);
        if (at < 0) break;
        if (!append_view_part(s, &out, source, owner, start, at - start, wide)) return ERROR;
        if (limit > 0) --limit;
        start = at + pattern->needle.length;
    }
    if (!append_view_part(s, &out, source, owner, start, source.length - start, wide)) return ERROR;
    release_view_list(*dst);
    *dst = out;
    return OK;
}

#define VIEW_SPLIT(suffix, scan, wide) \
int rt_split_view_list##suffix(State *s, TextViewList *dst, Value *text, const unsigned char *separator, size_t length, int64_t limit) { \
    if (!contiguous_text_value(*text,wide ? 2 : 1)) return failure(s,E_DENIED); \
    if (!length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern((TextSpan){separator, (int64_t)length}, scan, wide); \
    return split_view_list(s, dst, span_of(*text), text->owner, &pattern, limit, wide); \
}
VIEW_SPLIT(, find_byte_baseline, false)
VIEW_SPLIT(_target, find_byte_target, false)
VIEW_SPLIT(_auto, select_find(s), false)
VIEW_SPLIT(16, NULL, true)
#undef VIEW_SPLIT

static int lines_view_list(State *s, TextViewList *dst, TextSpan source, Allocation *owner, bool wide, LineBreak find) {
    TextSpan text = source;
    TextViewList out = {0};
    for (int64_t start = 0; start < text.length;) {
        int64_t at = start;
        unsigned width = find(text, &at);
        if (!append_view_part(s, &out, source, owner, start, at - start, wide)) return ERROR;
        start = at + width;
        if (start < text.length && width == 1 && span_unit(wide, text, at) == '\r' &&
            span_unit(wide, text, start) == '\n') ++start;
    }
    release_view_list(*dst);
    *dst = out;
    return OK;
}

#define VIEW_LINES(suffix, wide, find) \
int rt_lines_view_list##suffix(State *s, TextViewList *dst, Value *text) { \
    if (!contiguous_text_value(*text,wide ? 2 : 1)) return failure(s,E_DENIED); \
    return lines_view_list(s, dst, span_of(*text), text->owner, wide, find); \
}
VIEW_LINES(, false, byte_line)
VIEW_LINES(8, false, utf8_line)
VIEW_LINES(16, true, utf16_line)
#undef VIEW_LINES

static TextSpan header_span(const unsigned char *header) {
    return (TextSpan){header ? header + TEXT_PREFIX : NULL, (int64_t)whole_text_length(header)};
}

#define HEADER_SPLIT(suffix, scan, wide, owned) \
int rt_split_view_list_header##suffix(State *s, TextViewList *dst, const unsigned char *header, const unsigned char *separator, size_t length, int64_t limit) { \
    if (!length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern((TextSpan){separator, (int64_t)length}, scan, wide); \
    return split_view_list(s, dst, header_span(header), owned ? whole_text_owner(header) : NULL, &pattern, limit, wide); \
}
HEADER_SPLIT(_owned, find_byte_baseline, false, true)
HEADER_SPLIT(_owned_target, find_byte_target, false, true)
HEADER_SPLIT(_owned_auto, select_find(s), false, true)
HEADER_SPLIT(16_owned, NULL, true, true)
HEADER_SPLIT(_static, find_byte_baseline, false, false)
HEADER_SPLIT(_static_target, find_byte_target, false, false)
HEADER_SPLIT(_static_auto, select_find(s), false, false)
HEADER_SPLIT(16_static, NULL, true, false)
#undef HEADER_SPLIT

#define HEADER_LINES(suffix, wide, find, owned) \
int rt_lines_view_list_header##suffix(State *s, TextViewList *dst, const unsigned char *header) { \
    return lines_view_list(s, dst, header_span(header), owned ? whole_text_owner(header) : NULL, wide, find); \
}
HEADER_LINES(_owned, false, byte_line, true)
HEADER_LINES(8_owned, false, utf8_line, true)
HEADER_LINES(16_owned, true, utf16_line, true)
HEADER_LINES(_static, false, byte_line, false)
HEADER_LINES(8_static, false, utf8_line, false)
HEADER_LINES(16_static, true, utf16_line, false)
#undef HEADER_LINES

#define BORROWED_SPAN_SPLIT(suffix, scan, wide) \
int rt_split_view_list_span_borrowed##suffix(State *s, TextViewList *dst, const TextBytes *source, const unsigned char *separator, size_t length, int64_t limit) { \
    if (!length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern((TextSpan){separator, (int64_t)length}, scan, wide); \
    TextSpan span = {(const unsigned char *)source->address, (int64_t)source->length}; \
    return split_view_list(s, dst, span, NULL, &pattern, limit, wide); \
}
BORROWED_SPAN_SPLIT(, find_byte_baseline, false)
BORROWED_SPAN_SPLIT(_target, find_byte_target, false)
BORROWED_SPAN_SPLIT(_auto, select_find(s), false)
BORROWED_SPAN_SPLIT(16, NULL, true)
#undef BORROWED_SPAN_SPLIT

#define BORROWED_SPAN_LINES(suffix, wide, find) \
int rt_lines_view_list_span_borrowed##suffix(State *s, TextViewList *dst, const TextBytes *source) { \
    TextSpan span = {(const unsigned char *)source->address, (int64_t)source->length}; \
    return lines_view_list(s, dst, span, NULL, wide, find); \
}
BORROWED_SPAN_LINES(, false, byte_line)
BORROWED_SPAN_LINES(8, false, utf8_line)
BORROWED_SPAN_LINES(16, true, utf16_line)
#undef BORROWED_SPAN_LINES

static TextBytes view_list_cell(const Allocation *array, size_t index) {
    TextBytes part;
    __builtin_memcpy(&part, array->data + view_list_payload(index), sizeof(part));
    return part;
}

int rt_get_view_span(State *s, TextBytes *dst, const TextViewList *list, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    *dst = view_list_cell(list->allocation, (size_t)pos);
    return OK;
}

int rt_get_view_list(State *s, Value *dst, const TextViewList *list, uint64_t index, unsigned flags) {
    int64_t pos = signed_bits(index + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    Allocation *array = list->allocation;
    TextBytes part = view_list_cell(array, (size_t)pos);
    Allocation *source = view_list_source(array);
    Value result = {.bits = part.address, .owner = source, .length = (int64_t)part.length,
                    .stride = wide_string(element(instruction_type(flags))) ? 2 : 1};
    replace(dst, retain(result));
    return OK;
}

static inline __attribute__((always_inline)) int join_view_list_header(State *s, unsigned char **dst, const TextViewList *list,
                                 const unsigned char *separator, size_t separator_length, bool wide, bool unique) {
    size_t length = 0, count = list->length;
    Allocation *array = list->allocation;
    if (count > 1 && separator_length > MAX_LENGTH) return failure(s, E_MEMORY);
    if (count) length = view_list_cell(array, 0).length;
    for (size_t j = 1; j < count; ++j) {
        length = view_join_length(length, view_list_cell(array, j).length, separator_length);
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
        TextBytes part = view_list_cell(array, j);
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

#define VIEW_JOIN(suffix, wide) \
int rt_join_view_list_header##suffix(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length) { \
    return join_view_list_header(s, dst, list, separator, length, wide, false); \
} \
int rt_join_unique_view_list_header##suffix(State *s, unsigned char **dst, const TextViewList *list, const unsigned char *separator, size_t length) { \
    return join_view_list_header(s, dst, list, separator, length, wide, true); \
} \
int rt_join_view_list##suffix(State *s, Value *dst, const TextViewList *list, const unsigned char *separator, size_t length) { \
    unsigned char *header = NULL; \
    if (join_view_list_header(s, &header, list, separator, length, wide, false)) return ERROR; \
    Value out = {.bits = (uintptr_t)whole_text_chars(header), .owner = whole_text_owner(header), \
                 .length = (int64_t)whole_text_length(header), .stride = wide ? 2 : 1}; \
    replace(dst, out); \
    return OK; \
}
VIEW_JOIN(, false)
VIEW_JOIN(16, true)
#undef VIEW_JOIN

int rt_leave_view_lists_plain(State *s, Value *frame, size_t slots, size_t views) {
    release_view_list_frame(frame + slots, views);
    return rt_leave_plain(s, frame, slots);
}

int rt_leave_view_lists_whole(State *s, Value *frame, size_t slots, size_t whole, size_t views) {
    const void *lists = (const void *)(uintptr_t)((uintptr_t)frame + whole_slot_offset(slots, whole));
    release_view_list_frame(lists, views);
    return rt_leave_whole_plain(s, frame, slots, whole);
}

int rt_leave_view_lists(State *s, Value *frame, size_t slots, size_t whole, size_t packed, size_t views) {
    if (s->tag && s->frame->duties) {
        Value checkpoint = {0};
        rt_unwind(s, &checkpoint);
    }
    const void *lists = (const void *)(uintptr_t)((uintptr_t)frame + packed_slot_offset(slots, whole, packed));
    release_view_list_frame(lists, views);
    return rt_leave_packed_plain(s, frame, slots, whole, packed);
}
