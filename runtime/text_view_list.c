#include "runtime.h"
#include "text_lines.h"
#include "text_view_list_layout.h"

_Static_assert(sizeof(TextBytes) == VIEW_LIST_CELL && sizeof(Allocation *) == VIEW_LIST_PREFIX, "text view list payload");

static TextSpan span_of(Value text) {
    return (TextSpan){data(text), text.length, text.stride};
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

static bool append_view_part(State *s, TextViewList *out, Value source, int64_t start, int64_t length) {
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
        Allocation *fresh = remap ? grow_direct(s, array, bytes) : acquire(s, bytes);
        if (!fresh) goto failed;
        if (!remap) {
            if (array) {
                move_bytes(fresh->data, array->data, view_list_payload(out->length));
                if (drop_reference(array)) reclaim(array);
            } else {
                retain_reference(source.owner);
                __builtin_memcpy(fresh->data, &source.owner, sizeof(source.owner));
            }
        }
        out->allocation = array = fresh;
    }
    TextBytes part = {.address = source.bits, .length = (size_t)length};
    if (length) part.address = (uintptr_t)(data(source) + start * source.stride);
    __builtin_memcpy(array->data + view_list_payload(out->length), &part, sizeof(part));
    out->length = needed;
    return true;
failed:
    release_view_list(*out);
    failure(s, E_MEMORY);
    return false;
}

static int split_view_list(State *s, TextViewList *dst, Value source, const Pattern *pattern, int64_t limit) {
    int64_t start = 0;
    TextViewList out = {0};
    while (limit && start < source.length) {
        int64_t at = find_span(pattern, span_of(source), start, pattern->wide);
        if (at < 0) break;
        if (!append_view_part(s, &out, source, start, at - start)) return ERROR;
        if (limit > 0) --limit;
        start = at + pattern->needle.length;
    }
    if (!append_view_part(s, &out, source, start, source.length - start)) return ERROR;
    release_view_list(*dst);
    *dst = out;
    return OK;
}

#define VIEW_SPLIT(suffix, scan, wide) \
int rt_split_view_list##suffix(State *s, TextViewList *dst, Value *text, Value *separator, unsigned info, Value *extra) { \
    (void)info; \
    if (!separator->length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern(span_of(*separator), scan, wide); \
    return split_view_list(s, dst, *text, &pattern, signed_bits(extra->bits)); \
}
VIEW_SPLIT(, find_byte_baseline, false)
VIEW_SPLIT(_target, find_byte_target, false)
VIEW_SPLIT(_auto, select_find(s), false)
VIEW_SPLIT(16, NULL, true)
#undef VIEW_SPLIT

static int lines_view_list(State *s, TextViewList *dst, Value source, bool wide, LineBreak find) {
    TextSpan text = span_of(source);
    TextViewList out = {0};
    for (int64_t start = 0; start < text.length;) {
        int64_t at = start;
        unsigned width = find(text, &at);
        if (!append_view_part(s, &out, source, start, at - start)) return ERROR;
        start = at + width;
        if (start < text.length && width == 1 && span_unit(wide, text, at) == '\r' &&
            span_unit(wide, text, start) == '\n') ++start;
    }
    release_view_list(*dst);
    *dst = out;
    return OK;
}

#define VIEW_LINES(suffix, wide, find) \
int rt_lines_view_list##suffix(State *s, TextViewList *dst, Value *text, Value *unused, unsigned info) { \
    (void)unused; \
    (void)info; \
    return lines_view_list(s, dst, *text, wide, find); \
}
VIEW_LINES(, false, byte_line)
VIEW_LINES(8, false, utf8_line)
VIEW_LINES(16, true, utf16_line)
#undef VIEW_LINES

static TextBytes view_list_cell(const Allocation *array, size_t index) {
    TextBytes part;
    __builtin_memcpy(&part, array->data + view_list_payload(index), sizeof(part));
    return part;
}

int rt_get_view_span(State *s, TextBytes *dst, const TextViewList *list, const Value *index, unsigned flags) {
    int64_t pos = signed_bits(index->bits + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    *dst = view_list_cell(list->allocation, (size_t)pos);
    return OK;
}

int rt_get_view_list(State *s, Value *dst, const TextViewList *list, const Value *index, unsigned flags) {
    int64_t pos = signed_bits(index->bits + (flags & RELATIVE ? list->length : 0));
    if (pos < 0 || (size_t)pos >= list->length) return failure(s, P_INDEX);
    Allocation *array = list->allocation;
    TextBytes part = view_list_cell(array, (size_t)pos);
    Allocation *source = view_list_source(array);
    Value result = {.bits = part.address, .owner = source, .length = (int64_t)part.length,
                    .stride = wide_string(element(instruction_type(flags))) ? 2 : 1};
    replace(dst, retain(result));
    return OK;
}

int rt_join_view_list(State *s, Value *dst, const TextViewList *list, Value *separator, unsigned info) {
    size_t length = 0, count = list->length;
    Value sep = *separator;
    Allocation *array = list->allocation;
    for (size_t j = 0; j < count; ++j) {
        length += view_list_cell(array, j).length;
        if (j) length += (size_t)sep.length;
        if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    }
    Type type = wide_string((info >> 8) & ~LIST) ? UTF16 : STR;
    size_t width = text_width(type);
    Value out = {0};
    if (allocate_value(s, &out, length, type)) return ERROR;
    unsigned char *p = data(out);
    for (size_t j = 0; j < count; ++j) {
        if (j) {
            copy_elements(p, sep, width);
            p += sep.length * width;
        }
        TextBytes part = view_list_cell(array, j);
        move_bytes(p, (const void *)part.address, part.length * width);
        p += part.length * width;
    }
    out.length = (int64_t)length;
    replace(dst, out);
    return OK;
}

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
