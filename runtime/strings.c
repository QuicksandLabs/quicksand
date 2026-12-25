#include "runtime.h"
#include "case_tables.h"
#include "text_reverse.h"
#include "text_trim.h"
#include <emmintrin.h>

static void transfer(unsigned char *out, Value text) {
    move_bytes(out,data(text),(size_t)text.length);
}

/* Callers establish exclusive access, either statically or at the remaining
 * shared-storage boundary. The allocator need not repeat that check, nor
 * dispatch on ownership mode. */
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
    Allocation *fresh = remap ? grow_unique_direct(s, old, capacity) : acquire_unique(s, capacity);
    if (!fresh && capacity > required)
        fresh = remap ? grow_unique_direct(s, old, required) : acquire_unique(s, required);
    *reused = remap;
    return fresh;
}

bool reserve_units(State *s, Value *text, size_t needed, size_t max, size_t width) {
    Allocation *old = text->owner;
    bool exclusive = old && exclusive_owner(old) &&
                     data(*text) == old->data + TEXT_PREFIX &&
                     ((old->extent & STACK_ALLOCATION) || allocation_region(old) == s->region);
    bool reused;
    Allocation *fresh = reserve_text_storage(s, old, (size_t)text->length, needed, max, width, exclusive, &reused);
    if (!fresh) return false;
    if (!reused) {
        fresh->references = 1;
        move_bytes(fresh->data+TEXT_PREFIX,data(*text),(size_t)text->length*width);
        release(*text);
    }
    text->owner = fresh;
    text->bits = (uintptr_t)(fresh->data + TEXT_PREFIX);
    text->stride = (int64_t)width;
    return true;
}

static inline __attribute__((always_inline)) bool reserve_whole_selected(State *s, unsigned char **header,
        size_t needed, size_t max, unsigned width, bool unique) {
    Allocation *old = whole_text_owner(*header);
    size_t length = whole_text_length(*header);
    bool exclusive = old && (unique || exclusive_owner(old)) &&
                     ((old->extent & STACK_ALLOCATION) || allocation_region(old) == s->region);
    bool reused;
    Allocation *fresh = reserve_text_storage(s, old, length, needed, max, width, exclusive, &reused);
    if (!fresh) return false;
    if (!reused) {
        if (!unique) fresh->references = 1;
        move_bytes(fresh->data + TEXT_PREFIX, whole_text_chars(*header), length * width);
        release_whole_text_selected(*header, unique);
    }
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(fresh->data + TEXT_PREFIX + length * 2, 0);
    else fresh->data[TEXT_PREFIX + length] = 0;
    *header = fresh->data;
    return true;
}

bool reserve_whole_text(State *s, unsigned char **header, size_t needed, size_t max) {
    return reserve_whole_selected(s, header, needed, max, 1, false);
}

bool reserve_whole_text16(State *s, unsigned char **header, size_t needed, size_t max) {
    return reserve_whole_selected(s, header, needed, max, 2, false);
}

bool reserve_unique_whole_text(State *s, unsigned char **header, size_t needed, size_t max) {
    return reserve_whole_selected(s, header, needed, max, 1, true);
}

bool reserve_unique_whole_text16(State *s, unsigned char **header, size_t needed, size_t max) {
    return reserve_whole_selected(s, header, needed, max, 2, true);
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
        move_bytes(p,data(items[i]),(size_t)items[i].length*width);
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
    if (times == 1 && dst == text) return OK;
    size_t filled = (size_t)text->length;
    if (times > MAX_LENGTH / filled) return failure(s, E_MEMORY);
    size_t length = filled * times;
    Value out = {0};
    if (dst == text) {
        if (!reserve_units(s, dst, length, MAX_LENGTH, width)) return failure(s, E_MEMORY);
        out = *dst;
    } else {
        if (allocate_value(s, &out, length, width == 2 ? UTF16 : STR)) return ERROR;
        move_bytes(data(out),data(*text),(size_t)text->length*width);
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

static Value substring(Value v,int64_t start,int64_t length,unsigned width) {
    if (length) v.bits=(uintptr_t)(data(v)+(size_t)start*width);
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

static TextSpan span_of(Value text) {
    return (TextSpan){data(text), text.length};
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

static bool append_slice(State *s, Value *out, Value source, int64_t start, int64_t length, Type list) {
    Value part=substring(source,start,length,text_width(element(list)));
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
        int64_t at = find_span(pattern, span_of(source), start, wide);
        if (at < 0) break;
        if (!append_slice(s, &out, source, start, at - start, list)) return ERROR;
        if (limit > 0) --limit;
        start = at + pattern->needle.length;
    }
    if (!append_slice(s, &out, source, start, source.length - start, list)) return ERROR;
    replace(dst, out);
    return OK;
}

#include "text_lines.h"

static int lines(State *s, Value *dst, Value source, bool wide, LineBreak find) {
    if (!contiguous_text_value(source,wide ? 2 : 1)) return failure(s,E_DENIED);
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

int rt_lines(State *s, Value *dst, Value *v) {
    return lines(s, dst, *v, false, byte_line);
}

int rt_lines8(State *s, Value *dst, Value *v) {
    return lines(s, dst, *v, false, utf8_line);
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
            move_bytes(data(out)+(size_t)out.length*width,data(sep),(size_t)sep.length*width);
            out.length += sep.length;
        }
        Value part = *item(parts, i);
        move_bytes(data(out)+(size_t)out.length*width,data(part),(size_t)part.length*width);
        out.length += part.length;
    }
    replace(dst, out);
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

#define SEARCH_HELPERS(suffix, scan, wide) \
int rt_split##suffix(State *s, Value *dst, Value *v, Value *arg, unsigned info, Value *extra) { \
    (void)info; \
    if (!contiguous_text_value(*v,wide ? 2 : 1) || !contiguous_text_value(*arg,wide ? 2 : 1)) return failure(s,E_DENIED); \
    if (!arg->length) return failure(s, E_SEPARATOR); \
    Pattern pattern = prepare_pattern(span_of(*arg), scan, wide); \
    return split(s, dst, *v, &pattern, signed_bits(extra->bits), wide); \
}

SEARCH_HELPERS(16, NULL, true)
SEARCH_HELPERS(, find_byte_baseline, false)
SEARCH_HELPERS(_target, find_byte_target, false)
SEARCH_HELPERS(_auto, select_find(s), false)

#define LEGACY_REPLACE(suffix, width) \
int rt_store_replaced_spans##suffix(State *s, Value *dst, const TextBytes *parts) { \
    unsigned char *header = NULL; \
    if (rt_replace_spans##suffix(s, &header, parts)) return ERROR; \
    replace(dst, (Value){.bits = (uintptr_t)whole_text_chars(header), .owner = whole_text_owner(header), \
                         .length = (int64_t)whole_text_length(header), .stride = width}); \
    return OK; \
}

LEGACY_REPLACE(, 1)
LEGACY_REPLACE(_target, 1)
LEGACY_REPLACE(_auto, 1)
LEGACY_REPLACE(16, 2)

static inline TextSpan whole_span(unsigned char *header) {
    return (TextSpan){whole_text_chars(header), (int64_t)whole_text_length(header)};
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
    return (uint64_t)span_occurrences(haystack, &pattern, false); \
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

#define CASE_SOURCE TextSpan
#define CASE_SIGMA sigma_final_span
#define CASE_CONVERT case_convert_span
#define CASE_DECODE span_decode_scalar
#define CASE_UNIT(v, at) ((v).base[(at)])
#define CASE_WIDE_UNIT(v, at) read_unit16((v).base + (at) * 2)
#include "case_convert.h"

int rt_case(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    (void)arg;
    bool upper = (info & 255) == UPPER;
    Type type = unqualified(info >> 8);
    bool wide = wide_string(type);
    if (!contiguous_text_value(*v,wide ? 2 : 1)) return failure(s,E_DENIED);
    if (wide || type == UTF8) {
        size_t length = case_convert_span(span_of(*v), upper, wide, NULL);
        if (length > MAX_LENGTH) return failure(s, E_MEMORY);
        Value out = {0};
        if (allocate_value(s, &out, length, wide ? UTF16 : STR)) return ERROR;
        case_convert_span(span_of(*v), upper, wide, data(out));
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
                                                              size_t length, bool upper, unsigned encoding, bool unique) {
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    unsigned width = encoding == UTF16 ? 2 : 1;
    TextSpan input = {data, (int64_t)length};
    size_t count = encoding == STR ? length : case_convert_span(input, upper, width == 2, NULL);
    if (count > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + (count + 1) * width) : acquire(s, TEXT_PREFIX + (count + 1) * width);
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
    release_whole_text_selected(*dst, unique);
    *dst = fresh->data;
    return OK;
}

int rt_case_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, STR, false);
}

int rt_case_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF8, false);
}

int rt_case_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF16, false);
}


int rt_unique_case_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, STR, true);
}

int rt_unique_case_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF8, true);
}

int rt_unique_case_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length, bool upper) {
    return native_case(s, dst, data, length, upper, UTF16, true);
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
                                                                  const unsigned char *data, size_t length, unsigned width, bool unique) {
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + (length + 1) * width) : acquire(s, TEXT_PREFIX + (length + 1) * width);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    move_bytes(out, data, length * width);
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = fresh->data;
    return OK;
}

int rt_clone_native_text(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 1, false);
}

int rt_clone_native_text16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 2, false);
}


int rt_unique_fixed_text(State *s, unsigned char **dst, const unsigned char *data, size_t length,
                         unsigned capacity, unsigned width) {
    size_t bytes;
    if (!capacity || !checked_text_storage(capacity,width,&bytes)) return failure(s,P_STACK);
    if (length > capacity) return failure(s,P_INDEX);
    Allocation *fresh = acquire_unique(s,bytes);
    if (!fresh) return failure(s,E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    move_bytes(out,data,length*width);
    __builtin_memcpy(fresh->data,&length,TEXT_PREFIX);
    if (width == 2) store_unit16(out + length*2,0);
    else out[length] = 0;
    release_unique_whole_text(*dst);
    *dst = fresh->data;
    return OK;
}

int rt_unique_clone_native_text(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 1, true);
}

int rt_unique_clone_native_text16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_text_copy(s, dst, data, length, 2, true);
}
static inline __attribute__((always_inline)) int native_reverse(State *s, unsigned char **dst,
                                                                 const unsigned char *data, size_t length, Type encoding, bool unique) {
    size_t width = text_width(encoding);
    if (length > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, TEXT_PREFIX + (length + 1) * width) : acquire(s, TEXT_PREFIX + (length + 1) * width);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data + TEXT_PREFIX;
    reverse_text(out, data, length, encoding);
    __builtin_memcpy(fresh->data, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(out + length * 2, 0);
    else out[length] = 0;
    release_whole_text_selected(*dst, unique);
    *dst = fresh->data;
    return OK;
}

int rt_reverse_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, STR, false);
}

int rt_reverse_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF8, false);
}

int rt_reverse_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF16, false);
}


int rt_unique_reverse_native_byte(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, STR, true);
}

int rt_unique_reverse_native8(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF8, true);
}

int rt_unique_reverse_native16(State *s, unsigned char **dst, const unsigned char *data, size_t length) {
    return native_reverse(s, dst, data, length, UTF16, true);
}
/* Legacy storage adapts to the same contiguous trim kernel as native
 * spans. It retains an existing allocation only at this unmigrated
 * Value boundary, not in the typed text algorithm. */
#define LEGACY_STRIP(name, width, trim) \
int name(State *s, Value *dst, Value *v, Value *arg, unsigned info) { \
    (void)arg; \
    if (!contiguous_text_value(*v,width)) return failure(s,E_DENIED); \
    TrimWindow window=trim(span_of(*v),info & 255); \
    replace(dst,retain(substring(*v,window.start,window.end-window.start,width))); \
    return OK; \
}
LEGACY_STRIP(rt_strip,1,trim_default_byte)
LEGACY_STRIP(rt_strip8,1,trim_default8)
LEGACY_STRIP(rt_strip16,2,trim_default16)
#undef LEGACY_STRIP

int rt_strip_set(State *s, Value *dst, Value *v, Value *arg, unsigned info) {
    Type type=unqualified(info >> 8);
    unsigned width=text_width(type);
    if (!contiguous_text_value(*v,width) || !contiguous_text_value(*arg,width)) return failure(s,E_DENIED);
    TrimWindow window=trim_set(span_of(*v),span_of(*arg),type,info & 255);
    replace(dst,retain(substring(*v,window.start,window.end-window.start,width)));
    return OK;
}
