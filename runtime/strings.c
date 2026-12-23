#include "runtime.h"
#include "case_tables.h"
#include "unicode_space.h"
#include "text_reverse.h"
#include "text_view_list_layout.h"

_Static_assert(sizeof(TextBytes) == VIEW_LIST_CELL && sizeof(Allocation *) == VIEW_LIST_PREFIX, "text view list payload");
#include <emmintrin.h>

static void transfer(unsigned char *out, Value text) {
    copy_elements(out, text, 1);
}

static Allocation *reserve_text_storage(State *s, Allocation *old, size_t length, size_t needed,
                                        size_t max, size_t width, bool exclusive, bool *reused) {
    if (needed > max || needed > MAX_LENGTH || needed < length) return NULL;
    size_t required = TEXT_PREFIX + (needed + 1) * width;
    if (exclusive && required <= payload_bytes(old)) {
        *reused = true;
        return old;
    }
    size_t units = 2 * length;
    size_t capacity = TEXT_PREFIX + ((units > max ? max : units) + 1) * width;
    bool remap = exclusive && direct_block(old);
    size_t available = available_heap(s) + (remap ? allocated_bytes(old) : 0);
    if (capacity < required || block_bytes(capacity) > available) capacity = required;
    Allocation *fresh = remap ? grow_direct(s, old, capacity) : acquire(s, capacity);
    if (!fresh && capacity > required)
        fresh = remap ? grow_direct(s, old, required) : acquire(s, required);
    *reused = remap;
    return fresh;
}

bool reserve_units(State *s, Value *text, size_t needed, size_t max, size_t width) {
    Allocation *old = text->owner;
    bool exclusive = old && exclusive_owner(old) && text->stride == (int64_t)width &&
                     data(*text) == old->data + TEXT_PREFIX &&
                     ((old->extent & STACK_ALLOCATION) || allocation_region(old) == s->region);
    bool reused;
    Allocation *fresh = reserve_text_storage(s, old, (size_t)text->length, needed, max, width, exclusive, &reused);
    if (!fresh) return false;
    if (!reused) {
        copy_elements(fresh->data + TEXT_PREFIX, *text, width);
        release(*text);
    }
    text->owner = fresh;
    text->bits = (uintptr_t)(fresh->data + TEXT_PREFIX);
    text->stride = (int64_t)width;
    return true;
}

bool reserve_whole_text(State *s, unsigned char **header, size_t needed, size_t max) {
    Allocation *old = whole_text_owner(*header);
    size_t length = whole_text_length(*header);
    bool exclusive = old && exclusive_owner(old) &&
                     ((old->extent & STACK_ALLOCATION) || allocation_region(old) == s->region);
    bool reused;
    Allocation *fresh = reserve_text_storage(s, old, length, needed, max, 1, exclusive, &reused);
    if (!fresh) return false;
    if (!reused) {
        move_bytes(fresh->data + TEXT_PREFIX, whole_text_chars(*header), length);
        release_whole_text(*header);
    }
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    fresh->data[TEXT_PREFIX + length] = 0;
    *header = fresh->data;
    return true;
}

bool reserve_whole_text16(State *s, unsigned char **header, size_t needed, size_t max) {
    Allocation *old = whole_text_owner(*header);
    size_t length = whole_text_length(*header);
    bool exclusive = old && exclusive_owner(old) &&
                     ((old->extent & STACK_ALLOCATION) || allocation_region(old) == s->region);
    bool reused;
    Allocation *fresh = reserve_text_storage(s, old, length, needed, max, 2, exclusive, &reused);
    if (!fresh) return false;
    if (!reused) {
        move_bytes(fresh->data + TEXT_PREFIX, whole_text_chars(*header), length * 2);
        release_whole_text(*header);
    }
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    store_unit16(fresh->data + TEXT_PREFIX + length * 2, 0);
    *header = fresh->data;
    return true;
}

bool reserve_text(State *s, Value *text, size_t needed, size_t max) {
    return reserve_units(s, text, needed, max, 1);
}

int rt_text_extend(State *s, Value *dst, Value *source, Value *suffix) {
    (void)source;
    if (!suffix->length) return OK;
    size_t length = (size_t)dst->length + (size_t)suffix->length;
    if (!reserve_text(s, dst, length, MAX_LENGTH)) return failure(s, E_MEMORY);
    transfer(data(*dst) + dst->length, *suffix);
    dst->length = (int64_t)length;
    terminate_text(*dst);
    return OK;
}

int rt_text_join(State *s, Value *dst, Value *items, Value *prefix, unsigned info) {
    bool grow = info & GROW_TEXT;
    size_t width = info & WIDE_TEXT ? 2 : 1;
    unsigned count = info & TEXT_PARTS;
    size_t start = grow ? (size_t)prefix->length : 0;
    size_t n = start;
    for (unsigned i = 0; i < count; ++i) {
        n += (size_t)items[i].length;
        if (n > MAX_LENGTH) return failure(s, E_MEMORY);
    }
    Value out = {0};
    if (grow) {
        if (n == start) return OK;
        if (!reserve_units(s, dst, n, MAX_LENGTH, width)) return failure(s, E_MEMORY);
        out = *dst;
    } else if (allocate_value(s, &out, n, width == 2 ? UTF16 : STR)) return ERROR;
    unsigned char *p = data(out) + start * width;
    for (unsigned i = 0; i < count; ++i) {
        copy_elements(p, items[i], width);
        p += items[i].length * width;
    }
    out.length = (int64_t)n;
    terminate_units(out, width);
    if (grow) *dst = out;
    else replace(dst, out);
    return OK;
}

int rt_text_repeat(State *s, Value *dst, Value *text, Value *count, unsigned type) {
    size_t width = type & WIDE_TEXT ? 2 : 1;
    type &= 255;
    uint64_t times = count->bits;
    if (!times || negative(type, times) || !text->length) {
        Value empty = bytes("\0", 0);
        empty.stride = (int64_t)width;
        replace(dst, empty);
        return OK;
    }
    if (times == 1) {
        if (dst != text) replace(dst, retain(*text));
        return OK;
    }
    size_t filled = (size_t)text->length;
    if (times > MAX_LENGTH / filled) return failure(s, E_MEMORY);
    size_t length = filled * times;
    Value out = {0};
    if (dst == text) {
        if (!reserve_units(s, dst, length, MAX_LENGTH, width)) return failure(s, E_MEMORY);
        out = *dst;
    } else {
        if (allocate_value(s, &out, length, width == 2 ? UTF16 : STR)) return ERROR;
        copy_elements(data(out), *text, width);
    }
    while (filled < length) {
        size_t n = length - filled < filled ? length - filled : filled;
        move_bytes(data(out) + filled * width, data(out), n * width);
        filled += n;
    }
    out.length = (int64_t)length;
    terminate_units(out, width);
    if (dst == text) *dst = out;
    else replace(dst, out);
    return OK;
}

static Value substring(Value v, int64_t start, int64_t length) {
    if (length) v.bits = (uintptr_t)(data(v) + start * v.stride);
    v.length = length;
    return v;
}

int rt_concat(State *s, Value *dst, Value *a, Value *b) {
    Value out = {0};
    int64_t size = a->length + b->length;
    if (allocate_value(s, &out, (size_t)size, false)) return ERROR;
    transfer(data(out), *a);
    transfer(data(out) + a->length, *b);
    out.length = size;
    replace(dst, out);
    return OK;
}

static int text_order(Value a, Value b, CompareBytes compare) {
    int64_t common = a.length < b.length ? a.length : b.length;
    int result = 0;
    if (common && a.stride == 1 && b.stride == 1) {
        result = compare(data(a), data(b), (size_t)common);
    } else {
        for (int64_t j = 0; j < common; ++j) {
            unsigned x = unit(a, j), y = unit(b, j);
            if (x != y) return x < y ? -1 : 1;
        }
    }
    if (result) return result;
    return (a.length > b.length) - (a.length < b.length);
}

static bool affix(Value text, Value pattern, unsigned info, CompareBytes compare) {
    if (pattern.length > text.length) return false;
    int64_t at = (info & 255) == STARTS ? 0 : text.length - pattern.length;
    return !text_order(substring(text, at, pattern.length), pattern, compare);
}

static TextSpan span_of(Value text) {
    return (TextSpan){data(text), text.length, text.stride};
}

Pattern search_pattern(Value needle, FindByte find) {
    return prepare_pattern(span_of(needle), find, false);
}

int64_t find_pattern(const Pattern *pattern, Value text, int64_t start) {
    return find_span(pattern, span_of(text), start, pattern->wide);
}

static int64_t occurrences(Value text, const Pattern *pattern) {
    return span_occurrences(span_of(text), pattern);
}

int rt_find_number(State *s, Value *dst, Value *v, Value *pattern, Type type) {
    Type t = element(type);
    for (int64_t i = 0; i < v->length; ++i) {
        if (!compare_numbers(t, list_value(*v, i, t).bits, pattern->bits)) {
            replace(dst, number((uint64_t)i));
            return OK;
        }
    }
    return failure(s, R_ABSENT);
}

int rt_count_number(State *s, Value *dst, Value *v, Value *pattern, Type type) {
    (void)s;
    Type t = element(type);
    uint64_t hits = 0;
    for (int64_t i = 0; i < v->length; ++i)
        hits += !compare_numbers(t, list_value(*v, i, t).bits, pattern->bits);
    replace(dst, number(hits));
    return OK;
}

int rt_find(State *s, Value *dst, Value *v, Value *pattern, unsigned type) {
    for (int64_t i = 0; i < v->length; ++i) {
        if (!compare_value(element(type), list_value(*v, i, element(type)), *pattern)) {
            replace(dst, number((uint64_t)i));
            return OK;
        }
    }
    return failure(s, R_ABSENT);
}

int rt_count(State *s, Value *dst, Value *v, Value *pattern, unsigned type) {
    (void)s;
    uint64_t count = 0;
    for (int64_t i = 0; i < v->length; ++i)
        count += !compare_value(element(type), list_value(*v, i, element(type)), *pattern);
    replace(dst, number(count));
    return OK;
}

static bool whitespace(unsigned c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

static bool append_slice(State *s, Value *out, Value source, int64_t start, int64_t length, Type list) {
    Value part = substring(source, start, length);
    if (!rt_append(s, out, &part, NULL, list)) return true;
    release(*out);
    return false;
}

static int split(State *s, Value *dst, Value source, const Pattern *pattern, int64_t limit, bool wide) {
    int64_t start = 0;
    Value out = {0};
    Type list = LIST | (wide ? UTF16 : STR);
    if (allocate_value(s, &out, 0, list)) return ERROR;
    while (limit && start < source.length) {
        int64_t at = find_pattern(pattern, source, start);
        if (at < 0) break;
        if (!append_slice(s, &out, source, start, at - start, list)) return ERROR;
        if (limit > 0) --limit;
        start = at + pattern->needle.length;
    }
    if (!append_slice(s, &out, source, start, source.length - start, list)) return ERROR;
    replace(dst, out);
    return OK;
}

typedef unsigned (*LineBreak)(TextSpan text, int64_t *at);

static unsigned byte_line(TextSpan text, int64_t *at) {
    int64_t i = *at;
    if (text.stride == 1) {
        __m128i newline = _mm_set1_epi8('\n'), carriage = _mm_set1_epi8('\r');
        for (; text.length - i >= 16; i += 16) {
            __m128i chunk = _mm_loadu_si128((const __m128i_u *)(const void *)(text.base + i));
            __m128i hits = _mm_or_si128(_mm_cmpeq_epi8(chunk, newline), _mm_cmpeq_epi8(chunk, carriage));
            unsigned mask = (unsigned)_mm_movemask_epi8(hits);
            if (mask) {
                *at = i + __builtin_ctz(mask);
                return 1;
            }
        }
    }
    for (int64_t offset = i * text.stride; i < text.length; ++i, offset += text.stride) {
        unsigned byte = text.base[offset];
        if (byte == '\r' || byte == '\n') break;
    }
    *at = i;
    return i < text.length;
}

static inline bool ascii_line_break(unsigned c) {
    return (c - 0x0a <= 3) || (c - 0x1c <= 2);
}

static int64_t ordinary_ascii_prefix(TextSpan text, int64_t at, bool wide) {
    unsigned width = wide ? 2 : 1;
    int64_t lanes = 16 / width;
    if (text.stride != width) return at;
    __m128i floor = wide ? _mm_set1_epi16(31) : _mm_set1_epi8(31);
    __m128i ceiling = _mm_set1_epi16(128);
    for (; text.length - at >= lanes; at += lanes) {
        const unsigned char *start = text.base + at * width;
        __m128i chunk = _mm_loadu_si128((const __m128i_u *)(const void *)start);
        __m128i plain = wide ? _mm_and_si128(_mm_cmpgt_epi16(chunk, floor), _mm_cmpgt_epi16(ceiling, chunk)) :
                             _mm_cmpgt_epi8(chunk, floor);
        if (_mm_movemask_epi8(plain) != 0xffff) break;
    }
    return at;
}

static unsigned utf8_line(TextSpan text, int64_t *at) {
    int64_t i = ordinary_ascii_prefix(text, *at, false), offset = i * text.stride;
    unsigned width = 0;
    for (; i < text.length; ++i, offset += text.stride) {
        unsigned byte = text.base[offset];
        if (byte < 0x20) {
            if (ascii_line_break(byte)) width = 1;
        } else if (byte == 0xc2 && text.length - i >= 2 && text.base[offset + text.stride] == 0x85) {
            width = 2;
        } else if (byte == 0xe2 && text.length - i >= 3 && text.base[offset + text.stride] == 0x80 &&
                   (unsigned)text.base[offset + 2 * text.stride] - 0xa8 <= 1) {
            width = 3;
        }
        if (width) break;
    }
    *at = i;
    return width;
}

static unsigned utf16_line(TextSpan text, int64_t *at) {
    int64_t i = ordinary_ascii_prefix(text, *at, true), offset = i * text.stride;
    for (; i < text.length; ++i, offset += text.stride) {
        unsigned code = read_unit16(text.base + offset);
        if (code < 0x80 ? ascii_line_break(code) : code == 0x85 || code - 0x2028 <= 1) break;
    }
    *at = i;
    return i < text.length;
}

static int lines(State *s, Value *dst, Value source, bool wide, LineBreak find) {
    Value out = {0};
    Type list = LIST | (wide ? UTF16 : STR);
    if (allocate_value(s, &out, 0, list)) return ERROR;
    TextSpan text = span_of(source);
    for (int64_t start = 0; start < text.length;) {
        int64_t at = start;
        unsigned width = find(text, &at);
        if (!append_slice(s, &out, source, start, at - start, list)) return ERROR;
        start = at + width;
        if (start < text.length && width == 1 && span_unit(wide, text, at) == '\r' &&
            span_unit(wide, text, start) == '\n') ++start;
    }
    replace(dst, out);
    return OK;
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
        int64_t at = find_pattern(pattern, source, start);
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

int rt_lines(State *s, Value *dst, Value *v) {
    return lines(s, dst, *v, false, byte_line);
}

int rt_lines8(State *s, Value *dst, Value *v) {
    return lines(s, dst, *v, false, utf8_line);
}

static int substitute(State *s, Value *dst, Value text, const Pattern *pattern, Value replacement) {
    int64_t change = replacement.length - pattern->needle.length;
    int64_t length = text.length;
    if (change) length += change * occurrences(text, pattern);
    Value out = {0};
    size_t width = pattern->wide ? 2 : 1;
    if (allocate_value(s, &out, (size_t)length, pattern->wide ? UTF16 : STR)) return ERROR;
    int64_t start = 0, at;
    while ((at = find_pattern(pattern, text, start)) >= 0) {
        copy_elements(data(out) + out.length * width, substring(text, start, at - start), width);
        out.length += at - start;
        copy_elements(data(out) + out.length * width, replacement, width);
        out.length += replacement.length;
        start = at + pattern->needle.length;
    }
    copy_elements(data(out) + out.length * width, substring(text, start, text.length - start), width);
    out.length = length;
    replace(dst, out);
    return OK;
}

static int join(State *s, Value *dst, Value parts, Value sep, Type type) {
    size_t length = 0;
    for (int64_t i = 0; i < parts.length; ++i) {
        length += (size_t)item(parts, i)->length;
        if (i) length += (size_t)sep.length;
        if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    }
    Value out = {0};
    size_t width = text_width(type);
    if (allocate_value(s, &out, length, type)) return ERROR;
    for (int64_t i = 0; i < parts.length; ++i) {
        if (i) {
            copy_elements(data(out) + out.length * width, sep, width);
            out.length += sep.length;
        }
        Value part = *item(parts, i);
        copy_elements(data(out) + out.length * width, part, width);
        out.length += part.length;
    }
    replace(dst, out);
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

static int validate(State *s, Value *dst, Value source, Type type, AsciiSpan span) {
    for (int64_t i = 0; i < source.length;) {
        if (source.stride == 1 && unit(source, i) < 128) {
            i += (int64_t)span(data(source) + i, (size_t)(source.length - i));
            if (i == source.length) break;
        }
        unsigned char buf[4] = {0};
        size_t left = (size_t)(source.length - i);
        size_t n = left < 4 ? left : 4;
        for (size_t j = 0; j < n; ++j) buf[j] = unit(source, i + (int64_t)j);
        size_t width = scalar_width(buf, n);
        if (!width || (unqualified(type) == ASCII && width > 1)) return failure(s, E_ENCODING);
        i += (int64_t)width;
    }
    replace(dst, retain(source));
    return OK;
}

int rt_join(State *s, Value *dst, Value *v, Value *arg) {
    return join(s, dst, *v, *arg, STR);
}

int rt_join16(State *s, Value *dst, Value *v, Value *arg) {
    return join(s, dst, *v, *arg, UTF16);
}

int rt_lines16(State *s, Value *dst, Value *v) {
    return lines(s, dst, *v, true, utf16_line);
}

void rt_affix16(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)s;
    int64_t at = (info & 255) == STARTS ? 0 : v->length - arg->length;
    bool result = v->length >= arg->length && !compare_bytes(data(*v) + at * 2, data(*arg), (size_t)arg->length * 2);
    replace(dst, number(result));
}

#define SEARCH_HELPERS(suffix, scan, wide, counter) \
int rt_find_text##suffix(State *s, Value *dst, Value *v, Value *arg) { \
    (void)s; \
    Pattern pattern = prepare_pattern(span_of(*arg), scan, wide); \
    int64_t found = find_pattern(&pattern, *v, 0); \
    if (found < 0) return failure(s, R_ABSENT); \
    replace(dst, number((uint64_t)found)); \
    return OK; \
} \
void rt_count_text##suffix(State *s, Value *dst, Value *v, Value *arg) { \
    (void)s; \
    if (arg->length == 1 && v->stride == 1 && !wide) { \
        CountByte count = counter; \
        replace(dst, number(count(data(*v), (size_t)v->length, *data(*arg)))); \
    } else { \
        Pattern pattern = prepare_pattern(span_of(*arg), scan, wide); \
        replace(dst, number((uint64_t)occurrences(*v, &pattern))); \
    } \
} \
void rt_substring##suffix(State *s, Value *dst, Value *needle, Value *text, unsigned invert) { \
    (void)s; \
    Pattern pattern = prepare_pattern(span_of(*needle), scan, wide); \
    bool found = find_pattern(&pattern, *text, 0) >= 0; \
    replace(dst, number(found != ((invert & 1) != 0))); \
} \
int rt_split##suffix(State *s, Value *dst, Value *v, Value *arg, unsigned info, Value *extra) { \
    (void)info; \
    if (!arg->length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern(span_of(*arg), scan, wide); \
    return split(s, dst, *v, &pattern, signed_bits(extra->bits), wide); \
} \
int rt_replace##suffix(State *s, Value *dst, Value *v, Value *arg, unsigned info, Value *extra) { \
    (void)info; \
    if (!arg->length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern(span_of(*arg), scan, wide); \
    return substitute(s, dst, *v, &pattern, *extra); \
}

#define TEXT_HELPERS(suffix, scan, compare, span, counter) \
SEARCH_HELPERS(suffix, scan, false, counter) \
void rt_affix##suffix(State *s, Value *dst, Value *v, Value *arg, unsigned info) { \
    (void)s; \
    replace(dst, number(affix(*v, *arg, info, compare))); \
} \
void rt_compare_text##suffix(State *s, Value *dst, Value *a, Value *b, unsigned info) { \
    (void)s; \
    replace(dst, number(relation((info >> 8) & 255, text_order(*a, *b, compare)))); \
} \
int rt_validate##suffix(State *s, Value *dst, Value *v, Value *arg, unsigned info) { \
    (void)arg; \
    return validate(s, dst, *v, info >> 8, span); \
}

SEARCH_HELPERS(16, NULL, true, NULL)
TEXT_HELPERS(, find_byte_baseline, compare_bytes, ascii_span, count_byte_baseline)
TEXT_HELPERS(_target, find_byte_target, compare_bytes_target, ascii_span_target, count_byte_target)
TEXT_HELPERS(_auto, select_find(s), select_compare(s), select_ascii(s), select_count(s))

static inline TextSpan whole_span(unsigned char *header) {
    return (TextSpan){whole_text_chars(header), (int64_t)whole_text_length(header), 1};
}

static ScalarNumber find_whole(State *s, unsigned char *text, unsigned char *needle, FindByte find) {
    Pattern pattern = prepare_pattern(whole_span(needle), find, false);
    int64_t found = find_span(&pattern, whole_span(text), 0, false);
    if (found < 0) {
        failure(s, R_ABSENT);
        return (ScalarNumber){.reason = R_ABSENT};
    }
    return (ScalarNumber){.bits = (uint64_t)found};
}

static uint64_t contains_whole(unsigned char *needle, unsigned char *text, unsigned invert, FindByte find) {
    Pattern pattern = prepare_pattern(whole_span(needle), find, false);
    return (find_span(&pattern, whole_span(text), 0, false) >= 0) != ((invert & 1) != 0);
}

#define WHOLE_SEARCH(suffix, find, count) \
ScalarNumber rt_find_whole##suffix(State *s, unsigned char *text, unsigned char *needle) { \
    return find_whole(s, text, needle, find); \
} \
uint64_t rt_count_whole##suffix(State *s, unsigned char *text, unsigned char *needle) { \
    (void)s; \
    TextSpan haystack = whole_span(text), query = whole_span(needle); \
    if (query.length == 1) return haystack.length ? \
        (count)(haystack.base, (size_t)haystack.length, *query.base) : 0; \
    Pattern pattern = prepare_pattern(query, find, false); \
    return (uint64_t)span_occurrences(haystack, &pattern); \
} \
uint64_t rt_contains_whole##suffix(State *s, unsigned char *needle, unsigned char *text, unsigned invert) { \
    (void)s; \
    return contains_whole(needle, text, invert, find); \
}

WHOLE_SEARCH(, find_byte_baseline, count_byte_baseline)
WHOLE_SEARCH(_target, find_byte_target, count_byte_target)
WHOLE_SEARCH(_auto, select_find(s), select_count(s))


static bool in_ranges(const uint32_t *ranges, size_t count, uint32_t scalar) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (scalar < ranges[2 * mid]) hi = mid;
        else if (scalar > ranges[2 * mid + 1]) lo = mid + 1;
        else return true;
    }
    return false;
}

static bool cased_scalar(uint32_t scalar) {
    return in_ranges(cased_ranges, sizeof(cased_ranges) / sizeof(*cased_ranges) / 2, scalar);
}

static bool ignorable_scalar(uint32_t scalar) {
    return in_ranges(ignorable_ranges, sizeof(ignorable_ranges) / sizeof(*ignorable_ranges) / 2, scalar);
}

static const CaseMapping *case_mapping(bool upper, uint32_t scalar) {
    const CaseMapping *table = upper ? upper_mappings : lower_mappings;
    size_t lo = 0, hi = upper ? sizeof(upper_mappings) / sizeof(*upper_mappings) :
                                sizeof(lower_mappings) / sizeof(*lower_mappings);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (scalar < table[mid].from) hi = mid;
        else if (scalar > table[mid].from) lo = mid + 1;
        else return &table[mid];
    }
    return NULL;
}

static size_t case_decode(Value source, int64_t at, bool wide, uint32_t *scalar) {
    size_t left = (size_t)(source.length - at);
    unsigned char bytes[4];
    if (wide) {
        const unsigned char *start = data(source) + at * source.stride;
        if (source.stride == 2) return decode_utf16(start, left, scalar);
        store_unit16(bytes, read_unit16(start));
        if (left > 1) store_unit16(bytes + 2, read_unit16(start + source.stride));
        return decode_utf16(bytes, left, scalar);
    }
    size_t count = left > 4 ? 4 : left;
    for (size_t i = 0; i < count; ++i) bytes[i] = unit(source, at + (int64_t)i);
    return decode_utf8(bytes, count, scalar);
}


#define CASE_SOURCE Value
#define CASE_SIGMA sigma_final
#define CASE_CONVERT case_convert
#define CASE_DECODE case_decode
#define CASE_UNIT(v, at) unit(v, at)
#define CASE_WIDE_UNIT(v, at) read_unit16(data(v) + (at) * (v).stride)
#include "case_convert.h"

static size_t case_span_decode(TextSpan source, int64_t at, bool wide, uint32_t *scalar) {
    size_t left = (size_t)(source.length - at);
    unsigned char bytes[4];
    if (wide) {
        const unsigned char *start = source.base + at * source.stride;
        if (source.stride == 2) return decode_utf16(start, left, scalar);
        store_unit16(bytes, read_unit16(start));
        if (left > 1) store_unit16(bytes + 2, read_unit16(start + source.stride));
        return decode_utf16(bytes, left, scalar);
    }
    if (source.stride == 1) return decode_utf8(source.base + at, left, scalar);
    size_t count = left > 4 ? 4 : left;
    for (size_t i = 0; i < count; ++i) bytes[i] = source.base[(at + (int64_t)i) * source.stride];
    return decode_utf8(bytes, count, scalar);
}


#define CASE_SOURCE TextSpan
#define CASE_SIGMA sigma_final_span
#define CASE_CONVERT case_convert_span
#define CASE_DECODE case_span_decode
#define CASE_UNIT(v, at) ((v).base[(at) * (v).stride])
#define CASE_WIDE_UNIT(v, at) read_unit16((v).base + (at) * (v).stride)
#include "case_convert.h"

int rt_case(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)arg;
    bool upper = (info & 255) == UPPER;
    Type type = unqualified(info >> 8);
    bool wide = wide_string(type);
    if (wide || type == UTF8) {
        size_t length = case_convert(*v, upper, wide, NULL);
        if (length > MAX_LENGTH) return failure(s, E_MEMORY);
        Value out = {0};
        if (allocate_value(s, &out, length, wide ? UTF16 : STR)) return ERROR;
        case_convert(*v, upper, wide, data(out));
        out.length = (int64_t)length;
        terminate_units(out, text_width(type));
        replace(dst, out);
        return OK;
    }
    if (duplicate(s, dst, *v, (size_t)v->length, false)) return ERROR;
    unsigned char *out = data(*dst);
    unsigned char first = upper ? 'a' : 'A';
    for (int64_t i = 0; i < dst->length; ++i) {
        if ((unsigned)(out[i] - first) < 26) out[i] ^= 32;
    }
    return OK;
}

/* Native case results carry only the ordinary length header, never Value.
   Source encoding is selected by the compiler, and the source is a span. */
static inline __attribute__((always_inline)) int native_case(State *s, unsigned char **dst, const unsigned char *data,
                                                              size_t length, bool upper, unsigned encoding) {
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    unsigned width = encoding == UTF16 ? 2 : 1;
    TextSpan input = {data, (int64_t)length, width};
    size_t count = encoding == STR ? length : case_convert_span(input, upper, width == 2, NULL);
    if (count > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = acquire(s, TEXT_PREFIX + (count + 1) * width);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    if (encoding == STR) {
        unsigned char first = upper ? 'a' : 'A';
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = data[i];
            out[i] = (unsigned)(c - first) < 26 ? c ^ 32 : c;
        }
    } else case_convert_span(input, upper, width == 2, out);
    __builtin_memcpy(fresh->data, &count, TEXT_PREFIX);
    if (width == 2) store_unit16(out + count * 2, 0);
    else out[count] = 0;
    release_whole_text(*dst);
    *dst = fresh->data;
    return OK;
}

int rt_case_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, STR);
}

int rt_case_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF8);
}

int rt_case_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF16);
}

int rt_reversed(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)arg;
    Type type = unqualified(info >> 8);
    Value out = {0};
    size_t length = (size_t)v->length;
    if (allocate_value(s, &out, length, wide_string(type) ? UTF16 : STR)) return ERROR;
    reverse_text(data(out), data(*v), length, type);
    out.length = v->length;
    terminate_units(out, text_width(type));
    replace(dst, out);
    return OK;
}

static inline __attribute__((always_inline)) int native_text_copy(State *s, unsigned char **dst,
                                                                  const unsigned char *data, size_t length, unsigned width) {
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * width);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    move_bytes(out, data, length * width);
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    release_whole_text(*dst);
    *dst = fresh->data;
    return OK;
}

int rt_clone_native_text(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 1);
}

int rt_clone_native_text16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 2);
}

static inline __attribute__((always_inline)) int native_reverse(State *s, unsigned char **dst,
                                                                 const unsigned char *data, size_t length, Type encoding) {
    size_t width = text_width(encoding);
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = acquire(s, TEXT_PREFIX + (length + 1) * width);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    reverse_text(out, data, length, encoding);
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    release_whole_text(*dst);
    *dst = fresh->data;
    return OK;
}

int rt_reverse_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, STR);
}

int rt_reverse_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF8);
}

int rt_reverse_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF16);
}

int rt_strip(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)s;
    (void)arg;
    unsigned op = info & 255;
    int64_t start = 0, end = v->length;
    if (op != RSTRIP) while (start < end && whitespace(unit(*v, start))) ++start;
    if (op != LSTRIP) while (start < end && whitespace(unit(*v, end - 1))) --end;
    replace(dst, retain(substring(*v, start, end - start)));
    return OK;
}

static size_t strip_scalar(Value text, int64_t at, Type type, uint32_t *scalar) {
    if (type == UTF16 || type == UTF8) {
        size_t width = case_decode(text, at, type == UTF16, scalar);
        if (width) return width;
    }
    *scalar = span_unit(type == UTF16, span_of(text), at);
    return 1;
}

static int64_t scalar_start(Value text, int64_t start, int64_t end, Type type) {
    int64_t last = end - 1;
    if (type == UTF16) {
        if (last > start && unit_kind(span_unit(true, span_of(text), last)) == LOW_SURROGATE) --last;
    } else if (type == UTF8) {
        while (last > start && end - last < 4 && (unit(text, last) & 0xc0) == 0x80) --last;
    }
    return last;
}

static inline __attribute__((always_inline)) bool unicode_ascii_space(uint32_t scalar) {
#define ASCII_BITS(first, last) | (((UINT64_C(1) << ((last) - (first) + 1)) - 1) << (first))
    const uint64_t spaces = 0 QS_UNICODE_ASCII_SPACES(ASCII_BITS);
#undef ASCII_BITS
    return scalar <= 32 && ((spaces >> scalar) & 1u);
}

static bool unicode_nonascii_space(uint32_t scalar) {
#define MATCH_SPACE(first, last) if (scalar - (first) <= (last) - (first)) return true;
    QS_UNICODE_NONASCII_SPACES(MATCH_SPACE)
#undef MATCH_SPACE
    return false;
}

static size_t space_utf8(Value text, int64_t at) {
    uint32_t scalar;
    size_t width = text.stride == 1 ?
                   decode_utf8(data(text) + at, (size_t)(text.length - at), &scalar) :
                   case_decode(text, at, false, &scalar);
    return width && unicode_nonascii_space(scalar) ? width : 0;
}

static inline bool space_utf16(TextSpan text, int64_t at) {
    unsigned scalar = span_unit(true, text, at);
    return scalar < 0x80 ? unicode_ascii_space(scalar) : unicode_nonascii_space(scalar);
}

int rt_strip16(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)s;
    (void)arg;
    unsigned op = info & 255;
    int64_t start = 0, end = v->length;
    TextSpan text = span_of(*v);
    if (op != RSTRIP) while (start < end && space_utf16(text, start)) ++start;
    if (op != LSTRIP) while (start < end && space_utf16(text, end - 1)) --end;
    replace(dst, retain(substring(*v, start, end - start)));
    return OK;
}

int rt_strip8(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)s;
    (void)arg;
    unsigned op = info & 255;
    int64_t start = 0, end = v->length;
    if (op != RSTRIP) while (start < end) {
        unsigned first = unit(*v, start);
        if (first < 0x80) {
            if (!unicode_ascii_space(first)) break;
            ++start;
        } else {
            size_t width = space_utf8(*v, start);
            if (!width) break;
            start += (int64_t)width;
        }
    }
    if (op != LSTRIP) while (start < end) {
        unsigned last = unit(*v, end - 1);
        if (last < 0x80) {
            if (!unicode_ascii_space(last)) break;
            --end;
        } else {
            int64_t at = scalar_start(*v, start, end, UTF8);
            if ((int64_t)space_utf8(*v, at) != end - at) break;
            end = at;
        }
    }
    replace(dst, retain(substring(*v, start, end - start)));
    return OK;
}

static bool strip_member(Value set, Type type, uint32_t scalar, const uint64_t *bytes, uint64_t mask) {
    if (scalar < 256) return (bytes[scalar / 64] >> (scalar % 64)) & 1u;
    if (!((mask >> (scalar % 64)) & 1u)) return false;
    for (int64_t at = 0; at < set.length;) {
        uint32_t member;
        size_t width = strip_scalar(set, at, type, &member);
        if (member == scalar) return true;
        at += (int64_t)width;
    }
    return false;
}

int rt_strip_set(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)s;
    unsigned op = info & 255;
    Type type = unqualified(info >> 8);
    uint64_t bytes[4] = {0}, mask = 0;
    int64_t start = 0, end = v->length;
    if (end && arg->length) {
        for (int64_t at = 0; at < arg->length;) {
            uint32_t scalar;
            at += (int64_t)strip_scalar(*arg, at, type, &scalar);
            uint64_t flag = UINT64_C(1) << (scalar % 64);
            if (scalar < 256) bytes[scalar / 64] |= flag;
            else mask |= flag;
        }
        if (op != RSTRIP) while (start < end) {
            uint32_t scalar;
            size_t width = strip_scalar(*v, start, type, &scalar);
            if (!strip_member(*arg, type, scalar, bytes, mask)) break;
            start += (int64_t)width;
        }
        if (op != LSTRIP) while (start < end) {
            uint32_t scalar;
            int64_t at = scalar_start(*v, start, end, type);
            if ((int64_t)strip_scalar(*v, at, type, &scalar) != end - at ||
                !strip_member(*arg, type, scalar, bytes, mask)) break;
            end = at;
        }
    }
    replace(dst, retain(substring(*v, start, end - start)));
    return OK;
}
