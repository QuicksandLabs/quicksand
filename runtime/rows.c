#include "runtime.h"

typedef struct {
    const RowLayout *layout;
    unsigned char *data;
    size_t capacity;
    int64_t first, step;
} Rows;

typedef struct {
    const RowLayout *layout;
    size_t capacity;
} StackRows;

_Static_assert(sizeof(StackRows) == MANAGED_PREFIX && MAX_STACK < INT32_MAX, "stack row layout");

static inline StackRows stack_rows(Value list) {
    StackRows header;
    __builtin_memcpy(&header, data(list), sizeof(header));
    return header;
}

static const RowLayout *layout_of(Value list) {
    if (borrowed_rows(list)) return stack_rows(list).layout;
    return list.owner ? managed_layout(list.owner) : (const RowLayout *)(uintptr_t)list.bits;
}

static Rows storage(Allocation *p, const RowLayout *layout) {
    return (Rows){layout, p->data + MANAGED_PREFIX, stored_capacity(p), 0, 1};
}

static Rows rows(Value list) {
    if (borrowed_rows(list)) {
        StackRows header = stack_rows(list);
        return (Rows){header.layout, data(list) + MANAGED_PREFIX, header.capacity, first_row(list), row_step(list)};
    }
    Rows view = storage(list.owner, managed_layout(list.owner));
    view.first = data(list) - view.data;
    view.step = list.stride;
    return view;
}

static inline unsigned char *column_at(const Rows *view, int64_t index, unsigned field) {
    const RowLayout *layout = view->layout;
    const RowColumn *column = layout->columns + field;
    size_t row = (size_t)(view->first + index * view->step);
    size_t block = layout->block;
    if (!block) return view->data + view->capacity * column->offset + row * column->width;
    size_t lane = row & (block - 1);
    return view->data + (row >> __builtin_ctz(block)) * layout->pitch + column->offset + lane * column->width;
}

static inline unsigned char *record_at(const Rows *view, int64_t index) {
    size_t row = (size_t)(view->first + index * view->step);
    return view->data + row * view->layout->pitch;
}

typedef struct {
    uint64_t receiver;
    int64_t table;
} RowView;

static inline bool view_leaf(Type type) {
    return !owned_type(type) && unqualified(type) >= 256 && !(type & POINTER_TYPE);
}

static inline Value cell(const unsigned char *p, Type type) {
    if (view_leaf(type)) {
        RowView cell_view;
        __builtin_memcpy(&cell_view, p, sizeof(cell_view));
        return (Value){.bits = cell_view.receiver, .length = cell_view.table};
    }
    if (!owned_type(type)) return list_value(bytes(p, 1), 0, type);
    Value result;
    __builtin_memcpy(&result, p, sizeof(Value));
    return result;
}

enum { DROP_VALUES, RETAIN_VALUES, PUBLISH_VALUES };

static bool references(const Rows *view, int64_t start, int64_t count, unsigned operation) {
    const RowLeaf *leaves = row_leaves(view->layout);
    for (int k = 0; k < view->layout->slots; ++k) {
        RowLeaf leaf = leaves[k];
        if (!owned_type(leaf.type) || leaf.shape) continue;
        for (int64_t j = start; j < start + count; ++j) {
            unsigned char *p = column_at(view, j, leaf.column) + leaf.offset;
            Value value;
            __builtin_memcpy(&value, p, sizeof(value));
            if (operation == RETAIN_VALUES) retain(value);
#ifdef QS_THREADS
            else if (operation == PUBLISH_VALUES) {
                if (!publish_value(value)) return false;
            }
#endif
            else release(value);
        }
    }
    return true;
}

#ifdef QS_THREADS
bool publish_rows(Allocation *p, const RowLayout *layout) {
    Rows view = storage(p, layout);
    return references(&view, 0, (int64_t)managed_count(p), PUBLISH_VALUES);
}
#endif

void release_rows(Allocation *p, const RowLayout *layout) {
    Rows view = storage(p, layout);
    references(&view, 0, (int64_t)managed_count(p), DROP_VALUES);
}

static int allocate_rows(State *s, Value *dst, const RowLayout *layout, size_t capacity) {
    Value result = {.bits = (uintptr_t)layout, .stride = 1};
    if (capacity) {
        size_t bytes = row_payload(layout, capacity);
        Allocation *p = bytes == SIZE_MAX ? NULL : acquire(s, bytes);
        if (!p) return failure(s, E_MEMORY);
        set_managed_count(p, 0);
        set_stored_capacity(p, row_capacity(layout, payload_bytes(p)));
        set_managed_layout(p, layout);
        if (layout->managed) p->extent |= MANAGED_LIST;
        result.owner = p;
        result.bits = (uintptr_t)(p->data + MANAGED_PREFIX);
    }
    replace(dst, result);
    return OK;
}

int rt_rows_new(State *s, Value *dst, const RowLayout *layout, Value *unused, unsigned capacity) {
    (void)unused;
    return allocate_rows(s, dst, layout, capacity);
}

void rt_rows_clear(State *s, Value *dst) {
    (void)s;
    replace(dst, (Value){.bits = (uintptr_t)layout_of(*dst), .stride = 1});
}

static void resize_rows(Value *v, int64_t length) {
    set_managed_count(v->owner, (size_t)length);
    v->length = length;
}

static void copy_cells(Rows out, int64_t start, Value source) {
    int64_t count = source.length;
    if (!count) return;
    Rows in = rows(source);
    const RowLayout *layout = out.layout;
    if (layout->block == 1 && in.layout->block == 1 && in.step == 1) {
        move_bytes(record_at(&out, start), record_at(&in, 0), (size_t)count * layout->pitch);
    } else {
        for (int k = 0; k < layout->count; ++k) {
            size_t width = layout->columns[k].width;
            if (!layout->block && !in.layout->block && in.step == 1) {
                move_bytes(column_at(&out, start, k), column_at(&in, 0, k), (size_t)count * width);
            } else {
                for (int64_t j = 0; j < count; ++j)
                    move_bytes(column_at(&out, start + j, k), column_at(&in, j, k), width);
            }
        }
    }
}

static void copy_range(Value *dst, int64_t start, Value source, bool transfer) {
    int64_t count = source.length;
    if (!count) return;
    Rows out = rows(*dst);
    copy_cells(out, start, source);
    if (transfer) set_managed_count(source.owner, 0);
    else if (out.layout->managed) references(&out, start, count, RETAIN_VALUES);
    resize_rows(dst, start + count);
}

static int clone_rows(State *s, Value *dst, Value source, size_t capacity, bool transfer) {
    Value fresh = {0};
    if (allocate_rows(s, &fresh, layout_of(source), capacity)) return ERROR;
    copy_range(&fresh, 0, source, transfer);
    replace(dst, fresh);
    return OK;
}

int rt_rows_clone(State *s, Value *dst, Value *source) {
    return clone_rows(s, dst, *source, (size_t)source->length, false);
}

static int ensure_rows(State *s, Value *v, size_t extra) {
    size_t length = (size_t)v->length;
    size_t needed = length + extra;
    if (needed > MAX_LENGTH) return failure(s, E_MEMORY);
    if (!needed) return OK;
    Allocation *p = v->owner;
    const RowLayout *layout = layout_of(*v);
    bool exclusive = p && exclusive_owner(p) && v->stride == 1 &&
                     data(*v) == p->data + MANAGED_PREFIX && managed_count(p) == length;
    size_t old_capacity = exclusive ? stored_capacity(p) : 0;
    if (old_capacity >= needed) return OK;
    size_t capacity = extra && 2 * length > needed ? 2 * length : needed;
    size_t available = available_heap(s);
    bool remap = !s->region && exclusive && direct_block(p);
    if (remap) available += allocated_bytes(p);
    if (block_bytes(row_payload(layout, capacity)) > available) capacity = needed;
    if (!remap) return clone_rows(s, v, *v, capacity, exclusive);
    size_t bytes = row_payload(layout, capacity);
    Allocation *grown = bytes == SIZE_MAX ? NULL : grow_unique_direct(s, p, bytes);
    if (!grown) return failure(s, E_MEMORY);
    unsigned char *base = grown->data + MANAGED_PREFIX;
    size_t current = row_capacity(layout, payload_bytes(grown));
    set_stored_capacity(grown, current);
    if (!layout->block) {
        for (int j = layout->count - 1; j > 0; --j) {
            const RowColumn *field = layout->columns + j;
            __builtin_memmove(base + current * field->offset, base + old_capacity * field->offset,
                              length * field->width);
        }
    }
    v->owner = grown;
    v->bits = (uintptr_t)base;
    return OK;
}

static int64_t position(Value list, Value index, unsigned flags) {
    return signed_bits(index.bits + (flags & RELATIVE ? (uint64_t)list.length : 0));
}

static bool valid_row(const RowLayout *layout, unsigned column, const Value *src) {
    if (!layout->inline_bytes) return true;
    const RowLeaf *leaves = row_leaves(layout);
    int first = column ? layout->columns[column - 1].first : 0;
    int count = column ? layout->columns[column - 1].slots : layout->slots;
    for (int j = 0; j < count; ++j) {
        RowLeaf leaf = leaves[first + j];
        if (!leaf.shape) continue;
        size_t length = (size_t)src[j].length;
        if (string(leaf.type) ? length > leaf.shape : length != leaf.shape) return false;
    }
    return true;
}

static Value inline_cell(unsigned char *p, RowLeaf leaf, Allocation *owner) {
    Value value = {.owner = owner, .length = leaf.shape};
    if (string(leaf.type)) {
        __builtin_memcpy(&value.length, p, TEXT_PREFIX);
        value.stride = text_width(leaf.type);
        p += TEXT_PREFIX;
    } else value.stride = element_bytes(element(leaf.type));
    value.bits = (uintptr_t)p;
    return value;
}

static void read_row(Value *dst, const Rows *view, int64_t index, unsigned column, bool keep, Allocation *owner) {
    const RowLayout *layout = view->layout;
    const RowLeaf *leaves = row_leaves(layout);
    int first = column ? layout->columns[column - 1].first : 0;
    int count = column ? layout->columns[column - 1].slots : layout->slots;
    size_t used = 0;
    for (int j = 0; j < count; ++j) {
        RowLeaf leaf = leaves[first + j];
        unsigned char *p = column_at(view, index, leaf.column) + leaf.offset;
        if (leaf.shape) {
            if (!keep) {
                size_t bytes = array_payload(NULL, leaf.type, leaf.shape);
                move_bytes(owner->data + used, p, bytes);
                p = owner->data + used;
                used += bytes;
            }
            replace(dst + j, retain(inline_cell(p, leaf, owner)));
        } else {
            Value value = cell(p, leaf.type);
            replace(dst + j, keep ? retain(value) : value);
        }
    }
}

static inline void write_row(const Rows *view, int64_t index, unsigned column, const Value *src,
                             bool overwrite, bool borrow) {
    const RowLayout *layout = view->layout;
    const RowLeaf *leaves = row_leaves(layout);
    int first = column ? layout->columns[column - 1].first : 0;
    int count = column ? layout->columns[column - 1].slots : layout->slots;
    for (int j = 0; j < count; ++j) {
        RowLeaf leaf = leaves[first + j];
        unsigned char *p = column_at(view, index, leaf.column) + leaf.offset;
        if (leaf.shape) {
            if (string(leaf.type)) {
                size_t width = text_width(leaf.type);
                copy_elements(p + TEXT_PREFIX, src[j], width);
                __builtin_memcpy(p, &src[j].length, TEXT_PREFIX);
                size_t used = (size_t)src[j].length * width;
                __builtin_memset(p + TEXT_PREFIX + used, 0, ((size_t)leaf.shape + 1) * width - used);
            } else copy_elements(p, src[j], element_bytes(element(leaf.type)));
        } else if (view_leaf(leaf.type)) {
            RowView cell_view = {src[j].bits, src[j].length};
            __builtin_memcpy(p, &cell_view, sizeof(cell_view));
        } else if (borrow && owned_type(leaf.type)) __builtin_memcpy(p, src + j, sizeof(Value));
        else if (overwrite && owned_type(leaf.type)) {
            Value old = cell(p, leaf.type);
            store_cell(p, src[j], leaf.type);
            release(old);
        } else store_cell(p, src[j], leaf.type);
    }
}

int rt_stack_rows(State *s, Value *dst, Value *inputs, unsigned char *storage, uint64_t info, uint64_t spreads) {
    StackRows header;
    __builtin_memcpy(&header.layout, storage, sizeof(header.layout));
    size_t capacity = info >> 32, count = stack_count(info);
    size_t bytes = row_payload(header.layout, capacity);
    if (!count || count > 64 || bytes > MAX_STACK) return failure(s, P_STACK);
    header.capacity = row_capacity(header.layout, bytes);
    __builtin_memcpy(storage, &header, sizeof(header));
    Rows out = {header.layout, storage + MANAGED_PREFIX, header.capacity, 0, 1};
    int64_t length = 0;
    for (size_t j = 0; j < count; ++j) {
        if (spreads & (UINT64_C(1) << j)) {
            Value source = *inputs++;
            if ((size_t)source.length > capacity - (size_t)length) return failure(s, P_STACK);
            copy_cells(out, length, source);
            length += source.length;
        } else {
            if ((size_t)length == capacity) return failure(s, P_STACK);
            if (!valid_row(header.layout, 0, inputs)) return failure(s, P_INDEX);
            write_row(&out, length++, 0, inputs, false, true);
            inputs += header.layout->slots;
        }
    }
    replace(dst, (Value){.bits = (uintptr_t)storage, .length = length, .stride = row_cursor(0, 1)});
    return OK;
}

int row_projection(State *s, Value *base, Value *value, int64_t index, unsigned slot, bool write) {
    const RowLayout *layout = layout_of(*base);
    if (slot >= layout->slots) return failure(s, P_INDEX);
    RowLeaf leaf = row_leaves(layout)[slot];
    if (leaf.shape || owned_type(leaf.type) || view_leaf(leaf.type)) return failure(s, P_INDEX);
    if (write && ensure_rows(s, base, 0)) return ERROR;
    Rows view = rows(*base);
    unsigned char *p = column_at(&view, index, leaf.column) + leaf.offset;
    if (write) store_cell(p, *value, leaf.type);
    else *value = cell(p, leaf.type);
    return OK;
}

int rt_rows_get(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = position(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    Rows view = rows(*base);
    read_row(dst, &view, pos, flags / ROW_COLUMN, true, base->owner);
    return OK;
}

int rt_rows_set(State *s, Value *base, Value *src, Value *index, unsigned flags) {
    int64_t pos = position(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    if (!valid_row(layout_of(*base), flags / ROW_COLUMN, src)) return failure(s, P_INDEX);
    if (ensure_rows(s, base, 0)) return ERROR;
    Rows view = rows(*base);
    write_row(&view, pos, flags / ROW_COLUMN, src, true, false);
    return OK;
}

int rt_rows_set_bits(State *s, Value *base, uint64_t bits, uint64_t index, unsigned flags) {
    Value input = number(bits), at = number(index);
    return rt_rows_set(s, base, &input, &at, flags);
}

int rt_rows_append(State *s, Value *base, Value *src) {
    if (!valid_row(layout_of(*base), 0, src)) return failure(s, P_INDEX);
    if (ensure_rows(s, base, 1)) return ERROR;
    Rows view = rows(*base);
    write_row(&view, base->length, 0, src, false, false);
    resize_rows(base, base->length + 1);
    return OK;
}

int rt_rows_extend(State *s, Value *base, Value *src) {
    if (!src->length) return OK;
    if (ensure_rows(s, base, (size_t)src->length)) return ERROR;
    copy_range(base, base->length, *src, false);
    return OK;
}

static void shift(const Rows *view, int64_t start, int64_t count, int step) {
    if (!count) return;
    const RowLayout *layout = view->layout;
    if (layout->block == 1) {
        __builtin_memmove(record_at(view, start + step), record_at(view, start), (size_t)count * layout->pitch);
        return;
    }
    for (int k = 0; k < layout->count; ++k) {
        size_t width = layout->columns[k].width;
        if (!layout->block)
            __builtin_memmove(column_at(view, start + step, k), column_at(view, start, k), (size_t)count * width);
        else {
            int64_t at = start + (step > 0 ? count - 1 : 0);
            for (int64_t j = 0; j < count; ++j, at -= step)
                move_bytes(column_at(view, at + step, k), column_at(view, at, k), width);
        }
    }
}

int rt_rows_insert(State *s, Value *base, Value *src, Value *index, unsigned flags) {
    int64_t pos = position(*base, *index, flags);
    if (pos < 0 || pos > base->length) return failure(s, P_INDEX);
    if (!valid_row(layout_of(*base), 0, src)) return failure(s, P_INDEX);
    if (ensure_rows(s, base, 1)) return ERROR;
    Rows view = rows(*base);
    shift(&view, pos, base->length - pos, 1);
    write_row(&view, pos, 0, src, false, false);
    resize_rows(base, base->length + 1);
    return OK;
}

int rt_rows_remove(State *s, Value *dst, Value *base, Value *index, unsigned flags) {
    int64_t pos = flags & ROW_LAST ? base->length - 1 : position(*base, *index, flags);
    if (pos < 0 || pos >= base->length) return failure(s, P_INDEX);
    if (ensure_rows(s, base, 0)) return ERROR;
    Rows view = rows(*base);
    size_t bytes = view.layout->inline_bytes;
    Allocation *owner = bytes ? acquire(s, bytes) : NULL;
    if (bytes && !owner) return failure(s, E_MEMORY);
    read_row(dst, &view, pos, 0, false, owner);
    if (owner) release((Value){.owner = owner});
    shift(&view, pos + 1, base->length - pos - 1, -1);
    resize_rows(base, base->length - 1);
    return OK;
}

static void swap_bytes(unsigned char *a, unsigned char *b, size_t n) {
    while (n >= 8) {
        uint64_t tmp;
        __builtin_memcpy(&tmp, a, 8);
        __builtin_memcpy(a, b, 8);
        __builtin_memcpy(b, &tmp, 8);
        a += 8;
        b += 8;
        n -= 8;
    }
    while (n--) {
        unsigned char x = *a;
        *a++ = *b;
        *b++ = x;
    }
}

static void swap_rows(const Rows *view, int64_t a, int64_t b) {
    if (a == b) return;
    if (view->layout->block == 1)
        swap_bytes(record_at(view, a), record_at(view, b), view->layout->pitch);
    else for (int k = 0; k < view->layout->count; ++k)
        swap_bytes(column_at(view, a, k), column_at(view, b, k), view->layout->columns[k].width);
}

int rt_rows_reverse(State *s, Value *base) {
    if (base->length < 2) return OK;
    if (ensure_rows(s, base, 0)) return ERROR;
    Rows view = rows(*base);
    for (int64_t j = 0; j < base->length / 2; ++j) swap_rows(&view, j, base->length - 1 - j);
    return OK;
}

int rt_rows_order(State *s, Value *dst, Value *base, Value *unused, unsigned initialize) {
    (void)unused;
    size_t n = base->length < 2 ? 0 : (size_t)base->length;
    if (allocate_value(s, dst, n, LIST | I32)) return ERROR;
    dst->length = (int64_t)n;
    if (initialize) {
        uint32_t *indices = (uint32_t *)(void *)data(*dst);
        for (uint32_t j = 0; j < n; ++j) indices[j] = j;
    }
    return OK;
}

int rt_rows_sort(State *s, Value *base, Value *order) {
    if (base->length < 2) return OK;
    if (order->length != base->length || order->stride != 4 || !order->owner || !exclusive_owner(order->owner))
        return failure(s, P_INDEX);
    uint32_t *indices = (uint32_t *)(void *)data(*order);
    uint32_t n = (uint32_t)order->length;
    const uint32_t pending = UINT32_C(1) << 31;
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t slot = indices[j] & ~pending;
        if (slot >= n || (indices[slot] & pending)) return failure(s, P_INDEX);
        indices[slot] |= pending;
    }
    if (ensure_rows(s, base, 0)) return ERROR;
    Rows view = rows(*base);
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t current = j;
        while (indices[current] & pending) {
            uint32_t next = indices[current] &= ~pending;
            if (next != j) swap_rows(&view, current, next);
            current = next;
        }
    }
    return OK;
}
