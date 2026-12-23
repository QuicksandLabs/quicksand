#include "runtime.h"
#include "slice_layout.h"

int compare_value(Type t, Value a, Value b) {
    if (!sequence(t)) return compare_numbers(t, a.bits, b.bits);
    int64_t common = a.length < b.length ? a.length : b.length;
    if (byte_string(t) && a.stride == 1 && b.stride == 1) {
        int result = compare_bytes(data(a), data(b), (size_t)common);
        if (result) return result;
        return (a.length > b.length) - (a.length < b.length);
    }
    for (int64_t i = 0; i < common; ++i) {
        if (wide_string(t)) {
            uint16_t x = read_unit16(data(a) + i * a.stride), y = read_unit16(data(b) + i * b.stride);
            if (x != y) return x < y ? -1 : 1;
        } else if (byte_string(t)) {
            unsigned char x = unit(a, i), y = unit(b, i);
            if (x != y) return x < y ? -1 : 1;
        } else {
            int result = compare_value(element(t), list_value(a, i, element(t)), list_value(b, i, element(t)));
            if (result) return result;
        }
    }
    return (a.length > b.length) - (a.length < b.length);
}

void rt_compare_numbers(State *s, Value *dst, Value *a, Value *b, unsigned info) {
    (void)s;
    Type type = element(info & 255);
    Operator op = (info >> 8) & 255;
    bool result;
    if (op == CONTAINS) {
        int64_t i = 0;
        while (i < b->length && compare_numbers(type, a->bits, list_value(*b, i, type).bits)) ++i;
        result = (i < b->length) != (info >> 16 != 0);
    } else {
        int order = 0;
        int64_t length = a->length < b->length ? a->length : b->length;
        for (int64_t i = 0; i < length && !order; ++i)
            order = compare_numbers(type, list_value(*a, i, type).bits, list_value(*b, i, type).bits);
        if (!order) order = (a->length > b->length) - (a->length < b->length);
        result = relation(op, order);
    }
    replace(dst, number(result));
}

void rt_compare(State *s, Value *dst, Value *a, Value *b, unsigned info) {
    (void)s;
    Type type = instruction_type(info);
    Operator op = (info >> 8) & 255;
    bool result = false;
    if (op == CONTAINS) {
        for (int64_t i = 0; i < b->length; ++i) {
            Value elem = byte_string(type) ? number(unit(*b, i)) : list_value(*b, i, element(type));
            if (!compare_value(element(type), *a, elem)) {
                result = true;
                break;
            }
        }
        if (info & (1u << 16)) result = !result;
    } else {
        result = relation(op, compare_value(type, *a, *b));
    }
    replace(dst, number(result));
}

void rt_length(State *s, Value *dst, Value *v) {
    (void)s;
    replace(dst, number((uint64_t)v->length));
}

int rt_clone(State *s, Value *dst, Value *v, Value *unused, unsigned type) {
    (void)unused;
    return duplicate(s, dst, *v, (size_t)v->length, type);
}

int rt_list(State *s, Value *dst, Value *a, Value *b, unsigned info) {
    (void)a;
    (void)b;
    return allocate_value(s, dst, list_reserve(info), instruction_type(info));
}

int unique(State *s, Value *v, size_t extra, Type type) {
    size_t length = (size_t)v->length;
    size_t needed = length + extra;
    if (needed > MAX_LENGTH) return failure(s, E_MEMORY);
    size_t size = element_bytes(element(type));
    size_t prefix = size == sizeof(Value) ? MANAGED_PREFIX : 0;
    Allocation *p = v->owner;
    bool exclusive = p && exclusive_owner(p) && v->stride == (int64_t)size &&
                     data(*v) == p->data + prefix && (!prefix || managed_count(p) == length);
    if (exclusive && needed * size + prefix <= payload_bytes(p)) return OK;
    if (!needed) return OK;
    size_t capacity = needed;
    if (extra && needed < 2 * length) capacity = 2 * length;
    size_t available = available_heap(s);
    bool remap = !s->region && exclusive && direct_block(p);
    if (remap) available += allocated_bytes(p);
    if (capacity > MAX_LENGTH || block_bytes(capacity * size + prefix) > available) capacity = needed;
    if (remap) {
        Allocation *grown = grow_direct(s, p, capacity * size + prefix);
        if (!grown) return failure(s, E_MEMORY);
        v->owner = grown;
        v->bits = (uintptr_t)(grown->data + prefix);
        return OK;
    }
    return duplicate(s, v, *v, capacity, type);
}

static void resized(Value *v, int64_t length) {
    v->length = length;
    if (v->stride == sizeof(Value)) set_managed_count(v->owner, (size_t)length);
}

int rt_append(State *s, Value *dst, Value *v, Value *unused, unsigned type) {
    (void)unused;
    Value value = *v;
    if (unique(s, dst, 1, type)) return ERROR;
    store_element(dst, dst->length, value, element(type));
    resized(dst, dst->length + 1);
    return OK;
}

int rt_push_bits(State *s, Value *dst, uint64_t bits, unsigned type) {
    Value value = number(bits);
    return rt_append(s, dst, &value, NULL, type);
}

int rt_extend(State *s, Value *dst, Value *src, Value *unused, unsigned type) {
    (void)unused;
    int64_t count = src->length;
    if (!count) return OK;
    if (unique(s, dst, (size_t)count, type)) return ERROR;
    copy_elements(data(*dst) + dst->length * dst->stride, *src, (size_t)dst->stride);
    if (dst->stride == sizeof(Value)) {
        for (int64_t i = 0; i < count; ++i) retain(*item(*dst, dst->length + i));
    }
    resized(dst, dst->length + count);
    return OK;
}

int rt_pop(State *s, Value *dst, Value *v, Value *unused, unsigned type) {
    (void)unused;
    if (v->length == 0) return failure(s, P_INDEX);
    if (unique(s, v, 0, type)) return ERROR;
    resized(v, v->length - 1);
    replace(dst, list_value(*v, v->length, element(type)));
    return OK;
}

static int64_t offset(Value base, Value index, unsigned flags) {
    return signed_bits(index.bits + (flags & RELATIVE ? (uint64_t)base.length : 0));
}

Value *rt_list_path(State *s, Value *base, Value *indices, unsigned path, Type type) {
    unsigned count = path & 255, relative = path >> 8;
    if (count >= list_depth(type)) {
        failure(s, P_INDEX);
        return NULL;
    }
    for (unsigned i = 0; i < count; ++i) {
        int64_t pos = offset(*base, indices[i], relative & (1u << i) ? RELATIVE : 0);
        if (pos < 0 || pos >= base->length) {
            failure(s, P_INDEX);
            return NULL;
        }
        if (unique(s, base, 0, type)) return NULL;
        base = item(*base, pos);
        type = element(type);
    }
    return base;
}

typedef struct {
    uint64_t receiver;
    int64_t table;
} DynamicView;

_Static_assert(sizeof(DynamicView) == 2 * sizeof(uintptr_t), "dynamic receiver layout");

int rt_view_list(State *s, Value *dst, Value *items, Value *unused, unsigned count) {
    (void)unused;
    if (count > MAX_HEAP / sizeof(DynamicView)) return failure(s, E_MEMORY);
    Value list = {.length = count, .stride = sizeof(DynamicView)};
    if (count) {
        Allocation *storage = acquire(s, count * sizeof(DynamicView));
        if (!storage) return failure(s, E_MEMORY);
        list.bits = (uintptr_t)storage->data;
        list.owner = storage;
        for (unsigned j = 0; j < count; ++j) {
            DynamicView view = {items[j].bits, items[j].length};
            __builtin_memcpy(storage->data + j * sizeof(view), &view, sizeof(view));
        }
    }
    replace(dst, list);
    return OK;
}

int rt_view_at(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    DynamicView view;
    __builtin_memcpy(&view, data(*base) + pos * base->stride, sizeof(view));
    replace(dst, (Value){.bits = view.receiver, .length = view.table});
    return OK;
}

static int view_room(State *s, Value *list, size_t extra) {
    size_t length = (size_t)list->length, needed = length + extra;
    if (needed > MAX_HEAP / sizeof(DynamicView)) return failure(s, E_MEMORY);
    Allocation *p = list->owner;
    if (p && exclusive_owner(p) && list->stride == sizeof(DynamicView) && data(*list) == p->data &&
        needed * sizeof(DynamicView) <= payload_bytes(p))
        return OK;
    size_t capacity = extra && needed < 2 * length ? 2 * length : needed;
    if (capacity > MAX_HEAP / sizeof(DynamicView) ||
        block_bytes(capacity * sizeof(DynamicView)) > available_heap(s))
        capacity = needed;
    Allocation *storage = acquire(s, capacity * sizeof(DynamicView));
    if (!storage) return failure(s, E_MEMORY);
    Value fresh = {.bits = (uintptr_t)storage->data, .owner = storage, .length = list->length,
                   .stride = sizeof(DynamicView)};
    copy_elements(storage->data, *list, sizeof(DynamicView));
    replace(list, fresh);
    return OK;
}

static void store_view(Value *list, int64_t pos, Value view) {
    DynamicView packed = {view.bits, view.length};
    __builtin_memcpy(data(*list) + pos * (int64_t)sizeof(packed), &packed, sizeof(packed));
}

int rt_view_append(State *s, Value *list, Value *item, Value *unused, unsigned flags) {
    (void)unused;
    (void)flags;
    Value view = *item;
    if (view_room(s, list, 1)) return ERROR;
    store_view(list, list->length, view);
    list->length += 1;
    return OK;
}

int rt_view_set(State *s, Value *list, Value *item, Value *index, unsigned flags) {
    int64_t pos = offset(*list, *index, flags);
    if (pos < 0 || pos >= list->length) return failure(s, P_INDEX);
    Value view = *item;
    if (view_room(s, list, 0)) return ERROR;
    store_view(list, pos, view);
    return OK;
}

int rt_insert(State *s, Value *base, Value *index, Value *value, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos > base->length) return failure(s, P_INDEX);
    Type type = instruction_type(flags);
    Value input = *value;
    if (unique(s, base, 1, type)) return ERROR;
    unsigned char *start = data(*base) + pos * base->stride;
    __builtin_memmove(start + base->stride, start, (size_t)((base->length - pos) * base->stride));
    store_element(base, pos, input, element(type));
    resized(base, base->length + 1);
    return OK;
}

int rt_remove(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Type type = instruction_type(flags);
    if (unique(s, base, 0, type)) return ERROR;
    Value removed = list_value(*base, pos, element(type));
    resized(base, base->length - 1);
    unsigned char *start = data(*base) + pos * base->stride;
    __builtin_memmove(start, start + base->stride, (size_t)((base->length - pos) * base->stride));
    replace(dst, removed);
    return OK;
}

int rt_extreme(State *s, Value *dst, Value *base, Value *unused, unsigned info) {
    (void)unused;
    Type type = element(info & 255);
    int order = info >> 8 == MINIMUM ? 1 : -1;
    if (!base->length) return failure(s, R_ABSENT);
    uint64_t result = list_value(*base, 0, type).bits;
    for (int64_t i = 1; i < base->length; ++i) {
        uint64_t next = list_value(*base, i, type).bits;
        if (compare_numbers(type, result, next) == order) result = next;
    }
    replace(dst, number(result));
    return OK;
}

int rt_extreme_text(State *s, Value *dst, Value *base, Value *unused, unsigned info) {
    (void)unused;
    int order = info >> 8 == MINIMUM ? 1 : -1;
    if (!base->length) return failure(s, R_ABSENT);
    Value result = *item(*base, 0);
    for (int64_t i = 1; i < base->length; ++i) {
        Value next = *item(*base, i);
        if (compare_value(element(info & 255), result, next) == order) result = next;
    }
    replace(dst, retain(result));
    return OK;
}

int rt_get(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Value v = byte_string(flags & 255) ? number(unit(*base, pos)) :
              retain(list_value(*base, pos, element(instruction_type(flags))));
    replace(dst, v);
    return OK;
}

int rt_parallel_unique(State *s, Value *dst, Value *a, Value *b, unsigned type) {
    (void)a;
    (void)b;
    return unique(s, dst, 0, type);
}

int rt_set(State *s, Value *base, Value *value, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Type type = element(instruction_type(flags));
    if (unique(s, base, 0, instruction_type(flags))) return ERROR;
    if (sequence(type)) replace(item(*base, pos), retain(*value));
    else store_element(base, pos, *value, type);
    return OK;
}

int rt_set_bits(State *s, Value *base, uint64_t value, uint64_t index, unsigned flags) {
    Value number_value = number(value), position = number(index);
    return rt_set(s, base, &number_value, &position, flags);
}

int rt_stream_bits(State *s, Value *base, uint64_t value, uint64_t index, unsigned flags) {
    int64_t pos = offset(*base, number(index), flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Type type = instruction_type(flags);
    if (!stream_type(type)) return failure(s, P_CAST);
    if (unique(s, base, 0, type)) return ERROR;
    unsigned char *p = data(*base) + pos * base->stride;
    if (base->stride == 8) {
        __asm__ volatile("movnti %1, (%0)\n\tsfence" : : "r"(p), "r"(value) : "memory");
    } else {
        uint32_t bits = (uint32_t)value;
        if (unqualified(element(type)) == F32) {
            float scalar = (float)real_bits(value);
            __builtin_memcpy(&bits, &scalar, sizeof(bits));
        }
        __asm__ volatile("movnti %1, (%0)\n\tsfence" : : "r"(p), "r"(bits) : "memory");
    }
    return OK;
}

int rt_stream(State *s, Value *base, Value *value, Value *index, unsigned flags) {
    return rt_stream_bits(s, base, value->bits, index->bits, flags);
}

static inline bool utf8_edit_span(const unsigned char *data, int64_t length, int64_t stride,
                                  int64_t pos, unsigned char byte) {
    if (data[pos * stride] < 128) return byte < 128;
    int64_t start = pos;
    while (start > 0 && pos - start < 3 && (data[start * stride] & 192) == 128) --start;
    unsigned char scalar[4];
    size_t n = (size_t)(length - start);
    if (n > sizeof(scalar)) n = sizeof(scalar);
    size_t index = (size_t)(pos - start);
    if (index >= n) return false;
    for (size_t i = 0; i < n; ++i) scalar[i] = data[(start + (int64_t)i) * stride];
    size_t original = scalar_width(scalar, n);
    scalar[index] = byte;
    return index < original && scalar_width(scalar, n) == original;
}

int rt_text_set(State *s, Value *base, Value *value, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Type type = unqualified(flags & 255);
    unsigned char byte = (unsigned char)value->bits;
    if (unit(*base, pos) == byte) return OK;
    if ((type == ASCII && byte >= 128) || (type == UTF8 && !utf8_edit_span(data(*base), base->length, base->stride, pos, byte)))
        return failure(s, E_ENCODING);
    if (!reserve_text(s, base, (size_t)base->length, (size_t)base->length)) return failure(s, E_MEMORY);
    data(*base)[pos] = byte;
    terminate_text(*base);
    return OK;
}

int rt_set16(State *s, Value *base, Value *value, Value *index, unsigned flags) {
    int64_t pos = offset(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    uint16_t existing = read_unit16(data(*base) + 2 * pos);
    uint16_t next = (uint16_t)value->bits;
    if (existing == next) return OK;
    if (unit_kind(existing) != unit_kind(next)) return failure(s, E_ENCODING);
    if (!reserve_units(s, base, (size_t)base->length, (size_t)base->length, 2)) return failure(s, E_MEMORY);
    store_unit16(data(*base) + 2 * pos, next);
    terminate_units(*base, 2);
    return OK;
}

static inline __attribute__((always_inline)) int set_whole_byte(State *s, unsigned char **header, uint64_t value, uint64_t index, unsigned flags, Type type) {
    size_t length = whole_text_length(*header);
    int64_t pos = signed_bits(index + (flags & RELATIVE ? length : 0));
    if (pos < 0 || (uint64_t)pos >= length) return failure(s, P_INDEX);
    unsigned char *chars = whole_text_chars(*header);
    unsigned char byte = (unsigned char)value;
    if (chars[pos] == byte) return OK;
    if ((type == ASCII && byte >= 128) ||
        (type == UTF8 && !utf8_edit_span(chars, (int64_t)length, 1, pos, byte)))
        return failure(s, E_ENCODING);
    if (!reserve_whole_text(s, header, length, length)) return failure(s, E_MEMORY);
    whole_text_chars(*header)[pos] = byte;
    return OK;
}

int rt_set_whole_text(State *s, unsigned char **header, uint64_t value, uint64_t index, unsigned flags) {
    return set_whole_byte(s, header, value, index, flags, STR);
}

int rt_set_whole_ascii(State *s, unsigned char **header, uint64_t value, uint64_t index, unsigned flags) {
    return set_whole_byte(s, header, value, index, flags, ASCII);
}

int rt_set_whole_utf8(State *s, unsigned char **header, uint64_t value, uint64_t index, unsigned flags) {
    return set_whole_byte(s, header, value, index, flags, UTF8);
}

int rt_set_whole_text16(State *s, unsigned char **header, uint64_t value, uint64_t index, unsigned flags) {
    size_t length = whole_text_length(*header);
    int64_t pos = signed_bits(index + (flags & RELATIVE ? length : 0));
    if (pos < 0 || (uint64_t)pos >= length) return failure(s, P_INDEX);
    uint16_t existing = read_unit16(whole_text_chars(*header) + pos * 2);
    uint16_t next = (uint16_t)value;
    if (existing == next) return OK;
    if (unit_kind(existing) != unit_kind(next)) return failure(s, E_ENCODING);
    if (!reserve_whole_text16(s, header, length, length)) return failure(s, E_MEMORY);
    store_unit16(whole_text_chars(*header) + pos * 2, next);
    return OK;
}

static bool boundary(Value text, int64_t pos) {
    return pos == 0 || pos == text.length || (unit(text, pos) & 192) != 128;
}

static bool boundary16(Value text, int64_t pos) {
    return pos == 0 || pos == text.length || unit_kind(read_unit16(data(text) + pos * 2)) != LOW_SURROGATE;
}

int rt_view_words(State *s, Value *dst, Value *base, const int64_t *bounds, unsigned flags) {
    uint32_t len = (uint32_t)base->length;
    int64_t lo = bounds[0], hi = bounds[1];
    if ((lo < 0 && !(flags & RELATIVE)) || (hi < 0 && !(flags & REL_END)))
        return failure(s, P_INDEX);
    uint32_t first = flags & OMIT_START ? 0 : contiguous_bound(lo, len, flags & RELATIVE);
    uint32_t end = flags & OMIT_END ? len : contiguous_bound(hi, len, flags & REL_END);
    if (unqualified(flags & 255) == UTF8 && (!boundary(*base, first) || !boundary(*base, end)))
        return failure(s, E_ENCODING);
    if (wide_string(flags & 255) && (!boundary16(*base, first) || !boundary16(*base, end)))
        return failure(s, E_ENCODING);
    uint32_t count = end > first ? end - first : 0;
    Value v = retain(*base);
    if ((flags & 255) == LIST && borrowed_rows(v)) {
        int64_t row = first_row(v), distance = row_step(v);
        if (count) row += (int64_t)first * distance;
        v.stride = row_cursor(row, distance);
    } else if (count) v.bits = (uintptr_t)(data(v) + (int64_t)first * v.stride);
    v.length = count;
    replace(dst, v);
    return OK;
}

int rt_view(State *s, Value *dst, Value *base, Value *bounds, unsigned flags) {
    const int64_t words[] = {signed_bits(bounds[0].bits), signed_bits(bounds[1].bits)};
    return rt_view_words(s, dst, base, words, flags);
}

int rt_reverse(State *s, Value *v, Value *a, Value *b, unsigned type) {
    (void)a;
    (void)b;
    if (v->length < 2) return OK;
    if (unique(s, v, 0, type)) return ERROR;
    reverse_elements(*v);
    return OK;
}
