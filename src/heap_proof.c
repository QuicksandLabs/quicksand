#include "heap_proof.h"
#include "rows.h"
#include "heap_layout.h"
#include "table_layout.h"
#include "slice_bound.h"
#include "outcome_text_origin.h"
#include <string.h>

enum { GLOBAL = 1, POOL = 2, ARENA = 4, PROOF_BYTES = 32 << 20 };

typedef struct HeapBound {
    size_t peak, retained;
    Token *missing;
    uint32_t result, take_result; /* unchanged incoming native owner, parameter slot */
    unsigned pending, allocators, direct_prefix;
    bool returned, exclusive;
} HeapBound;

typedef struct {
    uint32_t extent, charge, spare, lower, table, take_origin;
    uint32_t children, child_bound; // accounted key storage and its independent-copy upper bound
    bool stack, plain_row;
    const RowLayout *layout;
} Slot;

typedef struct {
    Instruction *make, *append;
    int index, limit;
    bool range;
} Collection;

typedef struct Point {
    Instruction *first;
    Slot *slots;
    size_t live;
    unsigned scopes, updates;
    bool queued;
} Point;

typedef struct {
    unsigned char *data;
    size_t capacity;
} Workspace;

typedef struct {
    HeapBound *bounds, *result;
    Instance *instance;
    Collection *collections;
    Point *points;
    uint32_t *ready;
    size_t pending;
    Slot *slots;
    unsigned count, scopes;
    size_t bytes, live, positions, remaining;
} Proof;

static uint32_t extent(uint64_t length) {
    return length <= MAX_LENGTH ? (uint32_t)length + 1 : 0;
}

static uint32_t join_extent(uint32_t a, uint32_t b) {
    if (!a || !b) return 0;
    return a > b ? a : b;
}

static void enqueue(Proof *p, uint32_t index) {
    size_t child = p->pending++;
    while (child) {
        size_t parent = (child - 1) / 2;
        if (p->ready[parent] < index) break;
        p->ready[child] = p->ready[parent];
        child = parent;
    }
    p->ready[child] = index;
}

static Point *dequeue(Proof *p) {
    Point *point = p->points + p->ready[0];
    uint32_t last = p->ready[--p->pending];
    size_t parent = 0;
    while (parent < p->pending / 2) {
        size_t child = 2 * parent + 1;
        if (child + 1 < p->pending && p->ready[child + 1] < p->ready[child]) ++child;
        if (p->ready[child] >= last) break;
        p->ready[parent] = p->ready[child];
        parent = child;
    }
    p->ready[parent] = last;
    point->queued = false;
    return point;
}

static bool merge(Proof *p, Label *label, size_t extra) {
    size_t index = label->position;
    if (index >= p->positions || extra > SIZE_MAX - p->live || p->remaining < p->count) return false;
    p->remaining -= p->count;
    Point *point = p->points + index;
    if (!point->slots) return false;
    size_t live = p->live + extra;
    if (!point->updates) {
        point->scopes = p->scopes;
        point->live = live;
        memcpy(point->slots, p->slots, p->bytes);
    } else {
        if (point->scopes != p->scopes) return false;
        bool changed = live > point->live;
        if (changed) point->live = live;
        for (unsigned j = 0; j < p->count; ++j) {
            Slot *a = point->slots + j;
            Slot b = p->slots[j];
            uint32_t length = join_extent(a->extent, b.extent);
            if (a->extent != length) {
                a->extent = point->updates < 4 ? length : 0;
                changed = true;
            }
            uint32_t table = join_extent(a->table, b.table);
            if (a->table != table) {
                a->table = point->updates < 4 ? table : 0;
                changed = true;
            }
            if (a->charge > b.charge) {
                a->charge = b.charge;
                changed = true;
            }
            if (a->children > b.children) {
                a->children = b.children;
                changed = true;
            }
            if (a->child_bound < b.child_bound) {
                a->child_bound = point->updates < 4 ? b.child_bound : UINT32_MAX;
                changed = true;
            }
            if (a->spare > b.spare) {
                a->spare = b.spare;
                changed = true;
            }
            if (a->take_origin && a->take_origin != b.take_origin) {
                a->take_origin = 0;
                changed = true;
            }
            if (a->stack && !b.stack) {
                a->stack = false;
                changed = true;
            }
            if (a->lower > b.lower) {
                a->lower = b.lower;
                changed = true;
            }
            if (a->layout && (a->layout != b.layout || a->plain_row != b.plain_row)) {
                a->layout = NULL;
                a->plain_row = false;
                changed = true;
            }
        }
        if (!changed) return true;
    }
    if (!point->queued) {
        if (++point->updates > 32) return false;
        enqueue(p, (uint32_t)index);
        point->queued = true;
    }
    return true;
}

static bool peak(Proof *p, size_t extra) {
    if (extra > SIZE_MAX - p->live) return false;
    size_t total = p->live + extra;
    if (p->result->peak < total) p->result->peak = total;
    return true;
}

static bool reservation(Proof *p, size_t payload, uint32_t *charge, size_t *usable) {
    size_t bytes = 0, room = SIZE_MAX;
    unsigned engines = p->result->allocators;
    if (!engines || (engines & ARENA)) return false;
    if (engines & GLOBAL) {
        bytes = heap_storage_bytes(payload, p->result->direct_prefix);
        if (bytes > MAX_HEAP) return false;
        room = bytes - ALLOCATION_HEADER - (bytes > DIRECT_THRESHOLD ? p->result->direct_prefix : 0);
    }
    if (engines & POOL) {
        if (payload > MAX_HEAP - ALLOCATION_ALIGNMENT) return false;
        size_t n = (size_t)1 << pool_order(payload + ALLOCATION_ALIGNMENT);
        if (bytes < n) bytes = n;
        if (room > n - ALLOCATION_ALIGNMENT) room = n - ALLOCATION_ALIGNMENT;
    }
    *charge = (uint32_t)bytes;
    if (usable) *usable = room;
    return true;
}

static void forget(Slot *slot) {
    slot->charge = 0;
    slot->children = 0;
    slot->spare = 0;
    slot->stack = false;
    slot->take_origin = 0;
}

static bool discard(Proof *p, Slot *slot) {
    size_t charge = (size_t)slot->charge + slot->children;
    if (charge > p->live) return false;
    p->live -= charge;
    *slot = (Slot){0};
    return true;
}

static bool replace_block(Proof *p, Slot *dst, Slot next) {
    size_t charge = (size_t)next.charge + next.children;
    if (!peak(p, charge) || !discard(p, dst)) return false;
    p->live += charge;
    *dst = next;
    return true;
}

static bool make_list(Proof *p, Slot *dst, size_t count, size_t stride, bool filled) {
    Slot result = {.extent = extent(filled ? count : 0)};
    if (count) {
        size_t prefix = stride == SLOT_SIZE ? MANAGED_PREFIX : 0;
        if (count > (MAX_HEAP - prefix) / stride) return false;
        size_t usable;
        if (!reservation(p, count * stride + prefix, &result.charge, &usable)) return false;
        if (!filled) result.spare = (uint32_t)((usable - prefix) / stride);
    }
    return replace_block(p, dst, result);
}

static bool plain_row_slot(Proof *p, int slot) {
    return p->instance->storage && slot > 0 && unique_row_home(p->instance->storage[slot]);
}

static bool make_rows(Proof *p, Slot *dst, const RowLayout *layout, size_t count, bool filled, bool plain) {
    if (!layout) return false;
    Slot result = {.extent = extent(filled ? count : 0), .layout = layout, .plain_row = plain};
    if (count) {
        size_t usable;
        size_t payload = plain ? plain_row_payload(layout, count) : row_payload(layout, count);
        if (!reservation(p, payload, &result.charge, &usable)) return false;
        size_t capacity = plain ? plain_row_capacity(layout, usable) : row_capacity(layout, usable);
        result.spare = (uint32_t)capacity - (filled ? (uint32_t)count : 0);
    }
    return replace_block(p, dst, result);
}

static void recognize_collection(Proof *p, size_t pc) {
    Point *at = p->points;
    Instruction *make = at[pc].first;
    Instruction *entry = make->next;
    bool table = make->op == TABLE_CLEAR;
    bool rows = make->op == ROW_NEW;
    if ((!table && (rows ? make->imm : list_reserve(make->imm))) || !entry || entry->op != IF_COMPARE || !entry->target ||
        !entry->next || entry->next->op != LABEL || entry->a != make->dst - 2 ||
        entry->b != make->dst - 1 || (entry->imm & 255) != I64 || pc < 3) return;
    size_t end = entry->target->position;
    if (end >= p->positions || end <= pc + 5 || end - pc > p->remaining) return;
    p->remaining -= end - pc;
    Instruction *back = at[end - 1].first;
    if (back->op != IF_COMPARE || back->target != entry->next->target ||
        back->a != entry->a || back->b != entry->b || (back->imm & 255) != I64) return;
    Operator test = entry->imm >> 8;
    Operator repeat = back->imm >> 8;
    Instruction *step = at[end - 2].first;
    size_t tail = end - 2;
    if (test == EQ && repeat == NE) {
        Instruction *begin = at[pc - 2].first;
        Instruction *limit = at[pc - 1].first;
        if (begin->op != ITER_BEGIN || begin->dst != entry->a || limit->op != ITER_END ||
            limit->dst != entry->b || limit->a != begin->a || step->op != ITER_NEXT ||
            step->dst != entry->a || step->a != begin->a || step->b != entry->a) return;
    } else {
        if ((test != GT || repeat != LE) && (test != GE || repeat != LT)) return;
        Instruction *one = at[--tail].first;
        if (one->op != CONSTANT || one->imm != 1 || one->dst <= make->dst ||
            step->op != MATH || step->imm != (I64 | (ADD << 8)) || step->a != entry->a ||
            step->b != one->dst || step->dst != entry->a) return;
    }
    Instruction *append = NULL;
    Opcode write = table ? TABLE_PUT : rows ? ROW_APPEND : APPEND;
    for (size_t j = pc + 3; j < tail; ++j) {
        Instruction *op = at[j].first;
        if (op->op >= READ_BINDING || op->op == LABEL) continue;
        if (op->target && op->target->position <= j) return;
        if (op->op == write && op->dst == make->dst && op->imm == make->imm && !append)
            append = op;
        else if (op->dst && op->dst <= make->dst &&
                 (op->dst >= entry->a || op->op != DROP)) return;
        if ((op->op == REMOVE || op->op == POP || op->op == ROW_REMOVE || op->op == TABLE_REMOVE) &&
            op->a == make->dst) return;
    }
    if (append) p->collections[make->dst] = (Collection){make, append, entry->a, entry->b, test == GT};
}

static bool capacity_charge(Proof *p, Instruction *make, size_t count, uint32_t *charge) {
    if (!count) {
        *charge = 0;
        return true;
    }
    size_t capacity = count == 1 ? count : 2 * (count - 1);
    if (make->op == ROW_NEW) {
        const RowLayout *layout = (const RowLayout *)make->text;
        return reservation(p, plain_row_slot(p, make->dst) ?
                           plain_row_payload(layout, capacity) : row_payload(layout, capacity), charge, NULL);
    }
    size_t stride = element_bytes(element(make->imm));
    size_t prefix = stride == SLOT_SIZE ? MANAGED_PREFIX : 0;
    return reservation(p, capacity * stride + prefix, charge, NULL);
}

static TableStorage proven_table_layout(Proof *p, const Slot *dst, Type type, uint32_t capacity) {
    if (p->instance->storage) {
        Type native = native_table_home(p->instance->storage[dst - p->slots]);
        if (native_text_key_table_type(native)) return native_text_table_storage(type, capacity);
        if (native_text_item_table_type(native)) return native_text_item_table_storage(type, capacity);
    }
    return table_storage(type, capacity);
}

static bool collect(Proof *p, Slot *dst, Collection *loop) {
    Slot index = p->slots[loop->index], limit = p->slots[loop->limit];
    if (!index.extent || !limit.extent) return false;
    size_t end = limit.extent - 1 + loop->range;
    size_t count = end > index.lower ? end - index.lower : 0;
    if (count > MAX_LENGTH) return false;
    uint32_t current, previous;
    if (loop->make->op == TABLE_CLEAR) {
        // Child header allocations are not accounted for by the
        // scalar collection summary. Do not certify an incomplete bound.
        if (p->instance->storage && native_table_owns_text(p->instance->storage[loop->make->dst]))
            return false;
        Type type = (Type)loop->make->imm;
        Slot next = {.extent = extent(count), .table = 1};
        if (count) {
            uint32_t capacity = table_capacity(count);
            if (!capacity) return false;
            size_t bytes = proven_table_layout(p, dst, type, capacity).bytes;
            if (bytes > MAX_HEAP || !reservation(p, bytes, &current, NULL)) return false;
            previous = 0;
            if (capacity > TABLE_MINIMUM &&
                !reservation(p, proven_table_layout(p, dst, type, capacity / 2).bytes, &previous, NULL)) return false;
            next.charge = current + previous;
            next.table = (uint32_t)bytes + 1;
        }
        return replace_block(p, dst, next);
    }
    if (!capacity_charge(p, loop->make, count, &current) ||
        !capacity_charge(p, loop->make, count ? count - 1 : 0, &previous)) return false;
    const RowLayout *layout = loop->make->op == ROW_NEW ? (const RowLayout *)loop->make->text : NULL;
    return replace_block(p, dst, (Slot){.extent = extent(count), .charge = current + previous, .layout = layout,
        .plain_row = layout && plain_row_slot(p, loop->make->dst)});
}

static bool grow(Proof *p, Slot *dst, size_t payload, uint32_t length) {
    uint32_t charge;
    if (!reservation(p, payload, &charge, NULL) || !peak(p, charge)) return false;
    if (!dst->charge) p->live += charge;
    else if (charge > dst->charge) {
        p->live += charge - dst->charge;
        dst->charge = charge;
    }
    dst->extent = length;
    dst->spare = 0;
    dst->stack = false;
    dst->take_origin = 0;
    return true;
}

static size_t table_bytes(Proof *p, Slot *dst, Type type, size_t count) {
    uint32_t capacity = table_capacity(count);
    return capacity ? proven_table_layout(p, dst, type, capacity).bytes : SIZE_MAX;
}

static bool new_table(Proof *p, Slot *dst, Type type, size_t reserve) {
    Slot next = {.extent = extent(reserve != 0), .table = 1};
    if (reserve) {
        size_t payload = table_bytes(p, dst, type, reserve);
        if (payload > MAX_HEAP || !reservation(p, payload, &next.charge, NULL)) return false;
        next.table = (uint32_t)payload + 1;
        next.spare = table_limit(table_capacity(reserve)) - 1;
    }
    return replace_block(p, dst, next);
}

static bool change_table(Proof *p, Slot *dst, Type type, bool insert) {
    if (!dst->extent || !dst->table) return false;
    size_t count = dst->extent - 1 + insert;
    if (!count) return true;
    if (dst->charge && dst->spare >= insert) {
        dst->spare -= insert;
        dst->extent = extent(count);
        return true;
    }
    if (dst->table == 1) return insert && new_table(p, dst, type, 1);
    size_t bytes = insert ? table_bytes(p, dst, type, count) : 0;
    if (bytes < dst->table - 1) bytes = dst->table - 1;
    if (bytes > MAX_HEAP || !grow(p, dst, bytes, extent(count))) return false;
    dst->table = (uint32_t)bytes + 1;
    return true;
}

static bool table_batch(Proof *p, Slot *dst, Type type, size_t count, size_t previous) {
    if (!count) return new_table(p, dst, type, 0);
    uint32_t capacity = table_capacity(count);
    if (!capacity) return false;
    size_t bytes = proven_table_layout(p, dst, type, capacity).bytes;
    if (bytes < previous) bytes = previous;
    Slot result = {.extent = extent(count)};
    if (bytes > MAX_HEAP || !reservation(p, bytes, &result.charge, NULL)) return false;
    result.table = (uint32_t)bytes + 1;
    if (capacity > TABLE_MINIMUM) {
        size_t prior = proven_table_layout(p, dst, type, capacity / 2).bytes;
        uint32_t charge;
        if (!reservation(p, prior, &charge, NULL) || !peak(p, (size_t)result.charge + charge)) return false;
    }
    return replace_block(p, dst, result);
}

static bool resize_views(Proof *p, Slot *dst, size_t extra) {
    if (!dst->extent) return false;
    size_t old = dst->extent - 1, needed = old + extra;
    if (needed > MAX_LENGTH) return false;
    if (!needed || ((dst->charge || dst->stack) && dst->spare >= extra)) {
        dst->spare -= (uint32_t)extra;
        dst->extent = extent(needed);
        return true;
    }
    size_t capacity = extra && 2 * old > needed ? 2 * old : needed;
    return grow(p, dst, capacity * 2 * sizeof(uintptr_t), extent(needed));
}

static bool resize_list(Proof *p, Slot *dst, Type type, size_t extra) {
    dst->take_origin = 0;
    if (!dst->extent || (row_record(type) && !dst->layout)) return false;
    size_t old = dst->extent - 1;
    size_t needed = old + extra;
    if (needed > MAX_LENGTH) return false;
    if (!needed || ((dst->charge || dst->stack) && dst->spare >= extra)) {
        dst->spare -= (uint32_t)extra;
        dst->extent = extent(needed);
        return true;
    }
    size_t capacity = extra && 2 * old > needed ? 2 * old : needed;
    if (dst->layout) return grow(p, dst, dst->plain_row ? plain_row_payload(dst->layout, capacity) :
                                row_payload(dst->layout, capacity), extent(needed));
    size_t stride = element_bytes(element(type));
    size_t prefix = stride == SLOT_SIZE ? MANAGED_PREFIX : 0;
    return grow(p, dst, capacity * stride + prefix, extent(needed));
}

static bool make_text(Proof *p, Slot *dst, size_t length, size_t width, bool update) {
    if (length > MAX_LENGTH) return false;
    size_t capacity = length;
    if (update) {
        if (!dst->extent) return false;
        size_t doubled = 2 * (size_t)(dst->extent - 1);
        if (capacity < doubled) capacity = doubled;
    }
    size_t payload = TEXT_PREFIX + (capacity + 1) * width;
    if (update) return grow(p, dst, payload, extent(length));
    Slot result = {.extent = extent(length)};
    if (!reservation(p, payload, &result.charge, NULL)) return false;
    return replace_block(p, dst, result);
}

static uint32_t formatted_extent(Type type, Slot value) {
    if (string(type)) return value.extent;
    if (!(type & LIST)) {
        unsigned n = formatted_width(type);
        return n ? extent(n) : 0;
    }
    unsigned n = formatted_width(element(type));
    if (!value.extent || !n) return 0;
    return extent(2 + (uint64_t)(value.extent - 1) * (n + 2));
}

static bool joined(Proof *p, Instruction *op, Slot *dst) {
    bool format = op->op == TEXT_FORMAT;
    if (format && !op->text) return false;
    bool update = !format && (op->imm & GROW_TEXT);
    if (update && !dst->extent) return false;
    size_t length = update ? dst->extent - 1 : 0;
    for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j) {
        Slot part = p->slots[op->a + j];
        uint32_t n = format ? formatted_extent((unsigned char)op->text[j], part) : part.extent;
        if (!n && format && (op->imm >> 16)) {
            *dst = (Slot){.extent = extent((op->imm >> 16) * 16 - TEXT_PREFIX - 1)};
            return true;
        }
        if (!n) return false;
        length += n - 1;
    }
    if (format && (op->imm >> 16)) {
        *dst = (Slot){.extent = extent(length)};
        return true;
    }
    return make_text(p, dst, length, !format && (op->imm & WIDE_TEXT) ? 2 : 1, update);
}

static bool allocates_result(Type type) {
    if (owned_type(type)) return true;
    Record *r = record(type);
    if (!r) return false;
    for (int j = 0; j < r->slots; ++j)
        if (owned_type(r->flat[j]) || r->flat[j] == UNION_SLOT) return true;
    return false;
}

static bool invoke(Proof *p, Instruction *op) {
    size_t maximum = 0, retained = 0;
    uint32_t result = 0, take_result = 0;
    bool exclusive = true;
    for (size_t j = 0; j < target_count(op); ++j) {
        Instance *callee = target_at(op, j);
        HeapBound *bound = p->bounds + callee->ordinal;
        if (bound->missing || bound->pending) return false;
        if (bound->peak > maximum) maximum = bound->peak;
        if (bound->retained > retained) retained = bound->retained;
        result = j ? join_extent(result, bound->result) : bound->result;
        take_result = j ? (take_result == bound->take_result ? take_result : 0) : bound->take_result;
        exclusive &= bound->exclusive;
    }
    // A static take packet moves the caller's existing charge rather
    // than allocating in the callee. On a successful scalar/void call
    // that owner is destroyed; an unchanged returned owner brings its
    // extent and charge back to the caller's result home. Failure edges
    // retain the conservative pre-call accounting.
    Slot transferred = {0};
    size_t consumed = 0;
    uint64_t taken = !op->dispatch && target_count(op) == 1 ? op->callee->typed_list_take_arguments : 0;
    if (taken) {
        for (uint64_t bits = taken; bits; bits &= bits - 1) {
            unsigned j = (unsigned)__builtin_ctzll(bits);
            Slot value = p->slots[op->a + j];
            if (take_result == j + 1) transferred = value;
            if (!allocates_result(op->callee->result))
                consumed += (size_t)value.charge + value.children;
        }
    }
    for (int j = 0; j < op->callee->arguments; ++j) forget(p->slots + op->a + j);
    if (op->target && !merge(p, op->target, maximum)) return false;
    if (!peak(p, maximum) || consumed > p->live) return false;
    p->live -= consumed;
    p->live += retained;
    if (op->callee->results) {
        memset(p->slots + op->dst, 0, sizeof(Slot) * (size_t)op->callee->results);
        if (take_result && take_result <= 64 && (taken & (UINT64_C(1) << (take_result - 1))))
            p->slots[op->dst] = transferred;
        else {
            p->slots[op->dst].extent = result;
            if (exclusive) p->slots[op->dst].charge = (uint32_t)retained;
        }
    }
    return true;
}

static bool transfer(Proof *p, Instruction *op) {
    if (op->op >= READ_BINDING) return true;
    Slot *dst = p->slots + op->dst;
    Slot *a = p->slots + op->a;
    Slot *b = p->slots + op->b;
    Type type = instruction_type(op->imm);
    if (path_indices(op)) return false;
    if (op->op == ENTER_SCOPE && op->imm == SCOPE_POOL) {
        if (!p->scopes) {
            if (!a->extent) return false;
            uint32_t charge;
            if (!reservation(p, pool_prefix() + a->extent - 1, &charge, NULL) || !peak(p, charge))
                return false;
            p->live += charge;
            for (unsigned j = 0; j < p->count; ++j) forget(p->slots + j);
        }
        ++p->scopes;
        return true;
    }
    if (op->op == EXIT_SCOPE && op->imm == SCOPE_POOL) {
        if (!p->scopes) return false;
        --p->scopes;
        return true;
    }
    if (p->scopes) {
        if (op->op == INVOKE) memset(dst, 0, sizeof(Slot) * (size_t)op->callee->results);
        else if (row_operation(op)) memset(dst, 0, sizeof(Slot) * (size_t)row_slots(op, 0));
        else if (op->dst) *dst = (Slot){0};
        return true;
    }
    bool owning_table = p->instance->storage && native_table_owns_text(p->instance->storage[op->dst]);
    bool owning_items = owning_table && native_table_owned_items(p->instance->storage[op->dst]);
    switch (op->op) {
    case CONSTANT:
        *dst = (Slot){.extent = extent(op->imm), .lower = (uint32_t)op->imm};
        return true;
    case TEXT: case TEXT16:
        *dst = (Slot){.extent = extent(op->imm)};
        return true;
    case COPY:
        if (dst == a) return true;
        if (!discard(p, dst)) return false;
        *dst = *a;
        if (p->instance->storage && (p->instance->storage[op->dst].header_list_alias ||
            (p->instance->whole_text_borrows && p->instance->whole_text_borrows[op->dst]) ||
            (p->instance->worker_borrowed_text_slots && p->instance->worker_borrowed_text_slots[op->dst]) ||
            (p->instance->storage[op->dst].borrowed_list &&
             (native_table_home(p->instance->storage[op->dst]) || op->cell_read_alias)))) {
            // The owner remains live in its own slot; the borrow carries
            // its extent but never its allocation charge.
            forget(dst);
            return true;
        }
        if (!op->native_text_last_use && (!op->next || op->next->op != DROP || op->next->dst != op->a)) forget(dst);
        if (dst->take_origin && (!p->instance->storage ||
            !p->instance->storage[op->a].unique_owner || !p->instance->storage[op->dst].unique_owner ||
            !p->instance->storage[op->a].list_home || !p->instance->storage[op->dst].list_home ||
            p->instance->storage[op->a].borrowed_list || p->instance->storage[op->dst].borrowed_list ||
            p->instance->storage[op->a].slice_home || p->instance->storage[op->dst].slice_home ||
            op->native || !op->next || op->next->op != DROP || op->next->dst != op->a ||
            op->target || op->next->target || op->reasons || op->next->reasons ||
            op->pins || op->next->pins || op->resource || op->next->resource ||
            op->inactive || op->next->inactive || op->profile != op->next->profile))
            dst->take_origin = 0;
        forget(a);
        return true;
    case DROP:
        return discard(p, dst);
    case ITER_BEGIN:
        *dst = (Slot){.extent = 1};
        return true;
    case LENGTH: case ITER_END:
        *dst = (Slot){.extent = a->extent};
        return true;
    case BORROW_VIEW:
        for (int j = 0; j < value_slots(op->imm); ++j) forget(a + j);
        break;
    case OPEN_VIEW:
        memset(dst, 0, sizeof(Slot) * (size_t)value_slots(op->imm));
        return true;
    case TABLE_NEW: {
        Slot *header = owning_items ? b : a;
        uint32_t moved = header->charge, bound = 0;
        if (owning_table && (!header->extent ||
            !reservation(p, TEXT_PREFIX + (size_t)header->extent *
                         text_width(owning_items ? table_item(op->imm) : table_key(op->imm)), &bound, NULL)))
            return false;
        forget(a);
        if (op->b) forget(b);
        if (!new_table(p, dst, (Type)op->imm, op->imm >> 32)) return false;
        if (owning_table) {
            // The header was already accounted for when it was allocated.
            // On successful first insertion its charge follows the owner.
            dst->children = moved;
            dst->child_bound = bound;
        }
        return true;
    }
    case TABLE_CLEAR:
        if (p->collections[op->dst].make == op) return collect(p, dst, p->collections + op->dst);
        return new_table(p, dst, (Type)op->imm, 0);
    case TABLE_PUT: {
        Slot *header = owning_items ? b : a;
        uint32_t moved = header->charge, bound = 0;
        bool was_empty = dst->extent == 1;
        if (owning_table && (!header->extent ||
            !reservation(p, TEXT_PREFIX + (size_t)header->extent *
                         text_width(owning_items ? table_item(op->imm) : table_key(op->imm)), &bound, NULL)))
            return false;
        forget(a);
        if (op->b) forget(b);
        if (p->collections[op->dst].append == op) return !owning_table;
        if (!change_table(p, dst, (Type)op->imm, true)) return false;
        if (owning_table) {
            if (bound > MAX_HEAP || dst->child_bound > MAX_HEAP - bound) return false;
            dst->child_bound += bound;
            // If the key was a duplicate, the incoming charge was
            // released rather than stored. Never subtract it without
            // proving insertion; retaining an upper bound is safe.
            if (was_empty) dst->children = moved;
            else if (owning_items) dst->children = 0;
        }
        return true;
    }
    case TABLE_REPLACE:
        if (owning_items) {
            uint32_t bound;
            if (!a->extent || !reservation(p, TEXT_PREFIX + (size_t)a->extent * text_width(table_item(op->imm)), &bound, NULL) ||
                bound > MAX_HEAP || dst->child_bound > MAX_HEAP - bound) return false;
            dst->child_bound += bound;
            // The old charge is unknown after a replacement. Do not
            // subtract a child charge unless the stored extent is proven.
            dst->children = 0;
        }
        forget(a);
        return change_table(p, dst, (Type)op->imm, false);
    case TABLE_REMOVE:
        // A popped owning item transfers an unknown allocation to the
        // caller slot; no exact finite heap certificate until tracked.
        if (p->instance->storage && native_table_owned_items(p->instance->storage[op->a])) return false;
        if (p->instance->storage && native_table_owned_keys(p->instance->storage[op->a]))
            a->children = 0; // which accounted key was removed is unknown
        if (!change_table(p, a, UNKNOWN, false)) return false;
        if (!(uint32_t)op->imm && a->extent > 1) --a->extent;
        break;
    case TABLE_UPDATE:
        if (!a->extent || !dst->extent || !dst->table) return false;
        if (a->extent == 1 || a == dst) return true;
        return table_batch(p, dst, (Type)op->imm, (size_t)dst->extent + a->extent - 2, dst->table - 1);
    case TABLE_COMBINE: {
        if (!a->extent || !b->extent) return false;
        size_t count = a->extent - 1;
        if ((unsigned)op->imm == TABLE_UNION) count += b->extent - 1;
        if ((unsigned)op->imm == TABLE_INTERSECTION && b->extent - 1 < count) count = b->extent - 1;
        return table_batch(p, dst, (Type)(op->imm >> 32), count, 0);
    }
    case TABLE_COLLECT: {
        size_t width = p->instance->storage && p->instance->storage[op->dst].header_list_home ?
                       sizeof(uint64_t) : element_bytes(element(type));
        return a->extent && make_list(p, dst, a->extent - 1, width, true);
    }
    case ROW_NEW:
        if (p->collections[op->dst].make == op) return collect(p, dst, p->collections + op->dst);
        return make_rows(p, dst, (const RowLayout *)op->text, op->imm, false, plain_row_slot(p, op->dst));
    case ROW_CLEAR:
        return replace_block(p, dst, (Slot){.layout = dst->layout, .extent = 1, .plain_row = dst->plain_row});
    case ROW_CLONE:
        return a->extent && make_rows(p, dst, a->layout, a->extent - 1, true, plain_row_slot(p, op->dst));
    case ROW_ORDER:
        return a->extent && make_list(p, dst, a->extent - 1, sizeof(uint32_t), true);
    case ROW_GET: {
        int count = row_slots(op, 0);
        memset(dst, 0, sizeof(Slot) * (size_t)count);
        const uint32_t *sizes = row_inline_sizes(op);
        if (sizes) {
            Instruction *copy = op->next;
            bool transient = count == 1 && copy && copy->op == ARRAY_STORAGE && copy->a == op->dst &&
                             !copy->reasons && copy->next && copy->next->op == DROP && copy->next->dst == op->dst;
            for (int j = 0; j < count; ++j) {
                if (!sizes[j]) continue;
                if (!transient) forget(a);
                dst[j].extent = extent(sizes[j]);
            }
        }
        return true;
    }
    case ROW_APPEND: case ROW_SET: case ROW_INSERT:
        // Child allocations moved into recursive rows are not covered by
        // the outer capacity bound. Do not issue a static certificate.
        if (p->instance->storage && native_row_home(p->instance->storage[op->dst]) &&
            native_recursive_row_layout(native_row_layout(p->instance->storage[op->dst]))) return false;
        for (int j = row_slots(op, 1); j; --j) forget(a + j - 1);
        if (p->collections[op->dst].append == op) return true;
        return (op->op == ROW_SET && dst->plain_row) || resize_list(p, dst, op->contract->type | LIST, op->op != ROW_SET);
    case ROW_EXTEND:
        return a->extent && resize_list(p, dst, op->contract->type | LIST, a->extent - 1);
    case ROW_REMOVE:
        if (!resize_list(p, a, op->contract->type | LIST, 0)) return false;
        if (a->layout->inline_bytes) {
            uint32_t charge;
            if (!reservation(p, a->layout->inline_bytes, &charge, NULL) || !peak(p, charge)) return false;
            p->live += charge;
        }
        if (a->extent > 1) --a->extent;
        memset(dst, 0, sizeof(Slot) * (size_t)row_slots(op, 0));
        return true;
    case ROW_REVERSE: case ROW_SORT:
        return dst->plain_row || resize_list(p, dst, op->contract->type | LIST, 0);
    case NEW_LIST:
        if (p->collections[op->dst].make == op) return collect(p, dst, p->collections + op->dst);
        return make_list(p, dst, list_reserve(op->imm), element_bytes(element(type)), false);
    case VIEW_LIST:
        return make_list(p, dst, op->imm, 2 * sizeof(uintptr_t), true);
    case STACK_ARGS:
        *dst = (Slot){.extent = extent(op->imm >> 32), .layout = (const RowLayout *)op->pack_layout};
        return true;
    case ARRAY_STORAGE: {
        const RowLayout *layout = (const RowLayout *)op->pack_layout;
        size_t count = op->imm >> 32;
        bool filled = array_mode(op->imm) != ARRAY_ELEMENTS;
        if (!(op->imm & PACK_OWNED)) {
            Slot value = {.layout = layout, .extent = extent(filled ? count : 0), .stack = true,
                          .spare = filled ? 0 : (uint32_t)count};
            return replace_block(p, dst, value);
        }
        if (layout) return make_rows(p, dst, layout, count, filled, false);
        if (string(type)) return make_text(p, dst, count, text_width(type), false);
        return make_list(p, dst, count, element_bytes(element(type)), filled);
    }
    case APPEND: case INSERT:
        if (nested_header_list_type(type)) return false;
        forget(op->op == INSERT ? b : a);
        if (p->collections[op->dst].append == op) return true;
        if (op->contract) return resize_views(p, dst, 1);
        return resize_list(p, dst, type, 1);
    case EXTEND:
        return a->extent && resize_list(p, dst, type, a->extent - 1);
    case POP: case REMOVE:
        if (!(op->op == POP && !op->c && !op->contract && !(op->reasons & (1u << E_MEMORY))) &&
            !resize_list(p, a, type, 0)) return false;
        if (a->extent > 1) --a->extent;
        a->take_origin = 0;
        break;
    case SET:
        if (string(type)) {
            if (dst->stack) return true;
            if (!dst->extent) return false;
            return grow(p, dst, TEXT_PREFIX + (size_t)dst->extent * text_width(type), dst->extent);
        }
        forget(a);
        if (op->contract) return resize_views(p, dst, 0);
        // A native scalar store writes directly into inline fixed
        // storage or a statically unique allocation. Extent affects
        // bounds, not heap usage; no owner copy is needed.
        if (op->native && native_outcome_scalar_list(type) && p->instance->storage) {
            Storage home = p->instance->storage[op->dst];
            if (home.fixed_array || (home.list_home && home.unique_owner && !home.borrowed_list && !home.slice_home))
                return true;
        }
        return resize_list(p, dst, type, 0);
    case REVERSE: case PAR_UNIQUE:
        return resize_list(p, dst, type, 0);
    case SORT: {
        if (!resize_list(p, dst, type, 0)) return false;
        if (dst->extent <= RADIX_LIMIT) return true;
        uint32_t work;
        size_t n = dst->extent - 1;
        return reservation(p, n * element_bytes(element(type)), &work, NULL) && peak(p, work);
    }
    case VIEW:
        // A compiler-selected owning snapshot allocates at formation.
        // The old generic retained view did not; do not undercount the
        // live source and independent payload in static heap ceilings.
        if (op->native_header_slice_source) {
            // Dynamic whole headers have independent child allocations.
            // A bound on the outer list length alone does not bound them.
            if (op->native_header_slice_source!=OUTCOME_TEXT_STATIC || !a->extent) return false;
            return make_list(p,dst,a->extent-1,sizeof(uintptr_t),true);
        }
        if (op->row_slice_plan == SLICE_COPY) {
            if (op->native_outcome_row_slice && p->instance->storage &&
                native_row_owns_headers(native_row_layout(p->instance->storage[op->a]))) return false;
            return a->extent && make_rows(p, dst, a->layout, a->extent - 1, true, plain_row_slot(p, op->dst));
        }
        if (op->slice_plan == SLICE_COPY) {
            if (!a->extent || op->b<=0 || (unsigned)op->b>=p->count-1) return false;
            Slot lo=p->slots[op->b],hi=p->slots[op->b+1];
            uint32_t upper=scalar_snapshot_upper(a->extent-1,lo.lower,lo.extent!=0,
                    hi.extent?hi.extent-1:0,hi.extent!=0,(unsigned)op->imm);
            if (op->native_owner_move) {
                if (dst==a || !discard(p,dst)) return false;
                *dst=*a;
                dst->extent=extent(upper);
                dst->take_origin = 0;
                *a=(Slot){0};
                return true;
            }
            return make_list(p,dst,upper,element_bytes(element(type)),true);
        }
        if (op->row_slice_plan == SLICE_BORROW || op->slice_plan == SLICE_BORROW)
            return replace_block(p, dst, (Slot){.extent = a->extent, .layout = a->layout, .plain_row = a->plain_row});
        forget(a);
        *dst = (Slot){.extent = a->extent, .layout = a->layout, .plain_row = a->plain_row};
        return true;
    case CLONE:
        if (nested_header_list_type((Type)op->imm)) return false;
        if (!a->extent) return false;
        if (table_type((Type)op->imm)) {
            if (!a->table) return false;
            if (a->extent == 1) return replace_block(p, dst, (Slot){.extent = 1, .table = 1});
            // The legacy managed copy recursively allocates children.
            // Do not certify a static ceiling from only the table's bytes.
            if (!plain_scalar_table_type((Type)op->imm) &&
                !(p->instance->storage && (native_text_key_table_type(native_table_home(p->instance->storage[op->dst])) ||
                    native_text_item_table_type(native_table_home(p->instance->storage[op->dst])))))
                return false;
            Slot copy = *a;
            if (!reservation(p, a->table - 1, &copy.charge, NULL)) return false;
            if (owning_table) {
                if (copy.child_bound > MAX_HEAP) return false;
                copy.children = copy.child_bound;
            }
            return replace_block(p, dst, copy);
        }
        if (type & LIST) return make_list(p, dst, a->extent - 1,
            p->instance->storage && p->instance->storage[op->dst].header_list_static ?
                sizeof(uint64_t) : element_bytes(element(type)), true);
        return make_text(p, dst, a->extent - 1, text_width(type), false);
    case INPUT: {
        Slot line = {.extent = extent(op->imm)};
        if (op->imm && (!reservation(p, TEXT_PREFIX + op->imm + 1, &line.charge, NULL) ||
                        !peak(p, 2 * (size_t)line.charge))) return false;
        return replace_block(p, dst, line);
    }
    case FORMAT: {
        uint32_t length = formatted_extent(type, *a);
        return length && make_text(p, dst, length - 1, 1, false);
    }
    case TEXT_JOIN: case TEXT_FORMAT:
        return joined(p, op, dst);
    case TEXT_EXTEND: case CONCAT:
        return a->extent && b->extent && make_text(p, dst, (size_t)a->extent + b->extent - 2,
                                                   op->imm & WIDE_TEXT ? 2 : 1, op->op == TEXT_EXTEND);
    case TEXT_REPEAT:
        if (!a->extent || !b->extent) return false;
        if (dst != a) forget(a);
        return make_text(p, dst, (size_t)(a->extent - 1) * (b->extent - 1),
                         op->imm & WIDE_TEXT ? 2 : 1, dst == a);
    case TRANSCODE:
        if (!a->extent) return false;
        return make_text(p, dst, (size_t)(a->extent - 1) * (wide_string(type) ? 1 : 3),
                         text_width(type), false);
    case STRING_OP:
        if (type == TEXT_REVERSED) {
            Type encoding = (Type)(op->imm >> 8);
            return a->extent && make_text(p, dst, a->extent - 1, text_width(encoding), false);
        }
        if (type == UPPER || type == LOWER) {
            size_t count = a->extent ? a->extent - 1 : 0;
            Type encoding = (Type)(op->imm >> 8);
            if (wide_string(encoding)) return false;
            if (unqualified(encoding) == UTF8) count *= 3;
            return a->extent && make_text(p, dst, count, 1, false);
        }
        if (type == STRIP || type == LSTRIP || type == RSTRIP || type == VALIDATE) {
            forget(a);
            *dst = (Slot){.extent = a->extent};
            return true;
        }
        if (op->reasons & (1u << E_MEMORY)) return false;
        break;
    default:
        if (op->reasons & (1u << E_MEMORY)) return false;
        break;
    }
    if (op->dst) *dst = (Slot){0};
    return true;
}

static Token *walk(Proof *p, Instruction *op) {
    for (; op; op = op->next) {
        if (!p->remaining) return op->token;
        --p->remaining;
        switch (op->op) {
        case FINISH:
            if (allocates_result(op->imm) && p->result->retained < p->live)
                p->result->retained = p->live;
            if (sequence(op->imm)) {
                uint32_t n = p->slots[op->a].extent;
                p->result->result = p->result->returned ? join_extent(p->result->result, n) : n;
                uint32_t origin = p->slots[op->a].take_origin;
                p->result->take_result = p->result->returned ?
                    (p->result->take_result == origin ? origin : 0) : origin;
                bool exclusive = p->live && p->slots[op->a].charge == p->live;
                p->result->exclusive = exclusive && (!p->result->returned || p->result->exclusive);
                p->result->returned = true;
            }
            return NULL;
        case LABEL: case JUMP: case PROPAGATE:
            return !op->target || merge(p, op->target, 0) ? NULL : op->token;
        case FAIL:
            if (op->a && !(op->outcome_local_loans & 1)) forget(p->slots + op->a);
            return !op->target || merge(p, op->target, 0) ? NULL : op->token;
        case IF_TAG: case IF_REASON: case IF_COMPARE: case IF_TRUE: case IF_FALSE: case IF_CPU:
            if (op->direction != ONLY_NEXT && op->target && !merge(p, op->target, 0)) return op->token;
            if (op->direction == ONLY_JUMP) return NULL;
            continue;
        case SCHED_OPEN: case SCHED_CLOSE: case TASK_SPAWN: case TASK_AWAIT:
        case THREAD_START: case THREAD_JOIN: case PAR_FOR: return op->token;
        case INVOKE:
            if (!p->scopes) {
                if (!invoke(p, op)) return op->token;
                if (op->imm == NEVER) return NULL;
                continue;
            }
            break;
        default: break;
        }
        if (op->target && !merge(p, op->target, 0)) return op->token;
        if (!transfer(p, op)) return op->token;
    }
    return NULL;
}

static Token *measure(Instance *i, HeapBound *bounds, Workspace *space) {
    for (Resource *r = i->resources; r; r = r->next)
        if (r->cleanup && r->cleanup->allocation) return r->name;
    // Native expanded slice owners may allocate earlier than their
    // original source instructions. Measure the exact selected graph,
    // not an unexpanded approximation that misses those allocations.
    if (i->lowered && i->lowered->body.has_scalar_slices) {
        Instance *body=&i->lowered->body;
        body->ordinal=i->ordinal;
        body->allocation=i->allocation;
        i=body;
    }
    size_t labels = 0, positions = 1;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == LABEL) ++labels;
        ++positions;
    }
    size_t bytes = (size_t)i->slots * sizeof(Slot);
    size_t size = positions * sizeof(Point) + (size_t)i->slots * sizeof(Collection) +
                  (labels + 1) * bytes + labels * sizeof(uint32_t);
    if (size > PROOF_BYTES) return i->allocation;
    if (size > space->capacity) {
        size_t n = space->capacity ? space->capacity : 4096;
        while (n < size) n *= 2;
        space->data = resize_array(space->data, 0, space->capacity, n);
        space->capacity = n;
    }
    memset(space->data, 0, size);
    Point *points = (Point *)(void *)space->data;
    Collection *loops = (Collection *)(void *)(points + positions);
    Slot *slots = (Slot *)(void *)(loops + i->slots);
    Proof proof = {.bounds = bounds, .result = bounds + i->ordinal, .instance = i, .points = points,
                   .ready = (uint32_t *)(void *)(slots + (labels + 1) * i->slots),
                   .collections = loops, .remaining = PROOF_BYTES,
                   .slots = slots, .count = (unsigned)i->slots, .bytes = bytes, .positions = positions};
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        points[++pc].first = op;
        if (op->op != LABEL) continue;
        if (op->target->position != pc) return op->token;
        points[pc].slots = slots += i->slots;
    }
    for (pc = 1; pc < positions; ++pc)
        if (points[pc].first->op == NEW_LIST || points[pc].first->op == TABLE_CLEAR ||
            points[pc].first->op == ROW_NEW)
            recognize_collection(&proof, pc);
    for (int j = 1; j <= i->arguments; ++j)
        if (typed_list_take_argument(i, j - 1)) proof.slots[j].take_origin = (uint32_t)j;
    Token *missing = walk(&proof, i->first);
    while (!missing && proof.pending) {
        Point *point = dequeue(&proof);
        proof.live = point->live;
        proof.scopes = point->scopes;
        memcpy(proof.slots, point->slots, bytes);
        missing = walk(&proof, point->first->next);
    }
    return missing;
}

static void add_allocator(HeapBound *bounds, Instance **queue, size_t *tail, Instance *i, unsigned kind) {
    HeapBound *b = bounds + i->ordinal;
    if (kind & ~b->allocators) {
        b->allocators |= kind;
        queue[(*tail)++] = i;
    }
}

static void allocators(Program *p, HeapBound *bounds, Instance **queue) {
    if (!p->contexts) {
        for (Instance *i = p->instances; i; i = i->next) bounds[i->ordinal].allocators = GLOBAL;
        return;
    }
    size_t tail = 0;
    uint8_t *kinds = allocate(MAX_SLOTS + 1);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->caller_count || i == p->main || i->exported || i->function->test)
            add_allocator(bounds, queue, &tail, i, GLOBAL);
        bool guarded = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == ENTER_SCOPE && (op->imm == SCOPE_POOL || op->imm == SCOPE_ARENA)) {
                kinds[op->region_boundary] = op->imm == SCOPE_POOL ? POOL : ARENA;
                guarded = true;
            }
            if (op->op != INVOKE || !op->region_boundary) continue;
            unsigned kind = kinds[op->region_boundary];
            for (size_t j = 0; j < target_count(op); ++j)
                add_allocator(bounds, queue, &tail, target_at(op, j), kind ? kind : ARENA);
        }
        if (guarded) {
            memset(kinds, 0, (size_t)i->slots + 1);
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup) add_allocator(bounds, queue, &tail, r->cleanup, ARENA);
        }
    }
    for (size_t head = 0; head < tail; ++head) {
        Instance *i = queue[head];
        unsigned kind = bounds[i->ordinal].allocators;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) add_allocator(bounds, queue, &tail, r->cleanup, kind);
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != INVOKE || op->region_boundary) continue;
            for (size_t j = 0; j < target_count(op); ++j)
                add_allocator(bounds, queue, &tail, target_at(op, j), kind);
        }
    }
}

static bool needs_heap_summary(Instance *i) {
    return i->allocation || i->typed_list_take_arguments;
}

static HeapBound *inferred(Program *p, Instance *i) {
    if (p->heap_bounds) return p->heap_bounds + i->ordinal;
    size_t count = (size_t)p->instance_count;
    HeapBound *bounds = p->heap_bounds = allocate(count * sizeof(HeapBound));
    Instance **queue = allocate(3 * count * sizeof(Instance *));
    allocators(p, bounds, queue);
    for (size_t k = 0; k < count; ++k)
        bounds[k].direct_prefix = p->threaded ? TEAM_DIRECT_PREFIX : LOCAL_DIRECT_PREFIX;
    for (Instance *child = p->instances; child; child = child->next) {
        if (!needs_heap_summary(child)) continue;
        for (unsigned j = 0; j < child->caller_count; ++j) {
            Instance *caller = child->callers[j].instance;
            if (needs_heap_summary(caller)) ++bounds[caller->ordinal].pending;
        }
    }
    size_t tail = 0;
    for (Instance *f = p->instances; f; f = f->next)
        if (needs_heap_summary(f) && !bounds[f->ordinal].pending) queue[tail++] = f;
    Workspace space = {0};
    for (size_t head = 0; head < tail; ++head) {
        Instance *child = queue[head];
        HeapBound *summary = bounds + child->ordinal;
        summary->missing = measure(child, bounds, &space);
        // Nonallocating functions already have a zero additional heap
        // bound from the effect pass. Their optional ownership summary
        // can fail conservatively without making that bound unknown.
        if (!child->allocation && summary->missing) {
            summary->missing = NULL;
            summary->take_result = summary->result = 0;
            summary->peak = summary->retained = 0;
            summary->returned = summary->exclusive = false;
        }
        for (unsigned j = 0; j < child->caller_count; ++j) {
            Instance *caller = child->callers[j].instance;
            if (needs_heap_summary(caller) && !--bounds[caller->ordinal].pending) queue[tail++] = caller;
        }
    }
    for (Instance *f = p->instances; f; f = f->next)
        if (bounds[f->ordinal].pending) bounds[f->ordinal].missing = f->allocation;
    return bounds + i->ordinal;
}

void check_heap_bounds(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        Function *f = i->function;
        if (!f->heap_static || !i->allocation) continue;
        HeapBound *b = inferred(p, i);
        if (b->missing)
            error(b->missing, "unknown heap bound in '%s', cannot prove heap(%u, static)", f->name->text, f->heap_limit);
        if (b->peak > f->heap_limit)
            error(i->allocation, "heap bound of %zu bytes in '%s' exceeds heap(%u, static)",
                  b->peak, f->name->text, f->heap_limit);
    }
}

bool output_length_bound(Program *p, Instance *i, unsigned *length) {
    if (!i->allocation) return false;
    HeapBound *b = inferred(p, i);
    if (b->missing || !b->result) return false;
    *length = b->result - 1;
    return true;
}

void report_heap_bound(Program *p, Instance *i) {
    HeapBound *b = i->allocation ? inferred(p, i) : NULL;
    if (!b || (!b->missing && !b->peak)) puts("  heap: 0 bytes");
    else if (b->missing)
        printf("  heap: unknown at %s:%u:%u\n", b->missing->source->path, b->missing->line, b->missing->column);
    else printf("  heap: at most %zu bytes\n", b->peak);
}
