#include "swiss.h"

_Static_assert(sizeof(Swiss) == 32, "Swiss table metadata");
_Static_assert((MAX_HEAP & (MAX_HEAP - 1)) == 0, "heap limit must be a power of two");

static int next_seed(State *s, uint64_t *seed) {
    if (!s->hash_source) {
        uint64_t source;
        unsigned char *p = (unsigned char *)&source;
        size_t left = sizeof(source);
        while (left) {
            long n = linux_call(318, (long)(uintptr_t)p, (long)left, 0, 0, 0, 0);
            if (n == -4) continue;
            if (n <= 0) return failure(s, E_RANDOM);
            p += n;
            left -= (size_t)n;
        }
        s->hash_source = source;
    }
    uint64_t x = (s->hash_source += UINT64_C(0x9e3779b97f4a7c15));
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    *seed = x ^ (x >> 31);
    return OK;
}

static void reset_control(Swiss *t) {
    uint32_t capacity = t->mask + 1;
    t->deleted = 0;
    __builtin_memset(t->control, CTRL_EMPTY, capacity + CTRL_BLOCK);
    if (!(t->type & FLAT_TABLE)) __builtin_memset(table_dead(t), 0, dead_bytes(capacity));
}

static int allocate_table(State *s, Value *dst, Type type, uint32_t capacity, uint64_t seed) {
    TableStorage layout = table_storage(type, capacity);
    if (layout.bytes > MAX_HEAP) return failure(s, E_MEMORY);
    Allocation *owner = acquire(s, layout.bytes);
    if (!owner) return failure(s, E_MEMORY);
    if (layout.header) {
        owner->extent |= MANAGED_LIST;
        __builtin_memset(owner->data, 0, layout.header);
        set_managed_count(owner, (layout.header - MANAGED_PREFIX) / sizeof(Value));
    }
    Swiss *t = (Swiss *)(void *)(owner->data + layout.header);
    *t = (Swiss){.seed = seed, .mask = capacity - 1, .used = type & FLAT_TABLE ? capacity : 0,
                 .type = type, .keys = (uint32_t)layout.keys, .values = (uint32_t)layout.values};
    reset_control(t);
    replace(dst, (Value){.bits = (uintptr_t)t, .owner = owner});
    return OK;
}

int rt_table_new(State *s, Value *dst, unsigned reserve, Value *seed, Type type) {
    uint32_t capacity = table_capacity(reserve);
    if (!capacity) return failure(s, E_MEMORY);
    uint64_t salt = 0;
    if (type & TABLE_FIXED) salt = seed->bits;
    else if (next_seed(s, &salt)) return ERROR;
    return allocate_table(s, dst, type & ~TABLE_FIXED, capacity, salt);
}

static int detach(State *s, Value *v) {
    Allocation *owner = v->owner;
    if (exclusive_owner(owner)) return OK;
    Swiss *old = swiss(*v);
    TableStorage layout = table_storage(old->type, old->mask + 1);
    Allocation *copy = acquire(s, layout.bytes);
    if (!copy) return failure(s, E_MEMORY);
    move_bytes(copy->data, owner->data, layout.bytes);
    if (owner->extent & MANAGED_LIST) {
        copy->extent |= MANAGED_LIST;
        Value *items = (Value *)(void *)(copy->data + MANAGED_PREFIX);
        for (size_t i = 0; i < managed_count(copy); ++i) retain(items[i]);
    }
    v->bits = (uintptr_t)(copy->data + (data(*v) - owner->data));
    v->owner = copy;
    release((Value){.owner = owner});
    return OK;
}

static void write_cell(Value v, uint32_t pos, Value input, bool value) {
    Swiss *t = swiss(v);
    Type type = value ? table_item(t->type) : table_key(t->type);
    Value column = table_column(v, value ? t->values : t->keys, type);
    if (sequence(type)) replace(item(column, pos), retain(input));
    else store_element(&column, pos, input, type);
}

static void move_cell(unsigned char *to, unsigned char *from, Type type, bool swap, bool share) {
    size_t size = element_bytes(type);
    if (swap) {
        unsigned char previous[sizeof(Value)];
        move_bytes(previous, to, size);
        move_bytes(to, from, size);
        move_bytes(from, previous, size);
    } else {
        move_bytes(to, from, size);
        if (sequence(type)) {
            if (share) retain(*(Value *)(void *)to);
            else *(Value *)(void *)from = (Value){0};
        }
    }
}

static void move_entry(Value dst, uint32_t i, Value src, uint32_t j, bool swap) {
    Swiss *to = swiss(dst), *from = swiss(src);
    bool share = !exclusive_owner(src.owner);
    Type key = table_key(to->type), value = table_item(to->type);
    size_t width = element_bytes(key);
    move_cell(dst.owner->data + to->keys + i * width, src.owner->data + from->keys + j * width, key, swap, share);
    if (value) {
        width = element_bytes(value);
        move_cell(dst.owner->data + to->values + i * width, src.owner->data + from->values + j * width, value, swap, share);
    }
}

static uint32_t insert_position(Swiss *t, uint32_t slot, uint64_t hash) {
    if (t->control[slot] == CTRL_DELETED) --t->deleted;
    set_control(t, slot, (unsigned char)(hash >> 57));
    if (t->type & FLAT_TABLE) return slot;
    table_index(t)[slot] = t->used;
    return t->used++;
}

int rt_table_first(State *s, Value *dst, Value *key, Value *value, Type type, unsigned reserve) {
    if (rt_table_new(s, dst, reserve, NULL, type)) return ERROR;
    Swiss *t = swiss(*dst);
    uint64_t hash = table_hash(t, *key);
    uint32_t pos = insert_position(t, (uint32_t)hash & t->mask, hash);
    write_cell(*dst, pos, *key, false);
    if (table_item(type)) write_cell(*dst, pos, *value, true);
    dst->length = 1;
    return OK;
}

static int grow(State *s, Value *v) {
    Swiss *old = swiss(*v);
    Value next = {0};
    if (allocate_table(s, &next, old->type, 2 * (old->mask + 1), old->seed)) return ERROR;
    Swiss *t = swiss(next);
    for (uint32_t i = table_next(old, 0); i < old->used; i = table_next(old, i + 1)) {
        uint64_t hash = table_hash(t, table_read(*v, i, false));
        uint32_t pos = insert_position(t, table_vacant(t, hash), hash);
        move_entry(next, pos, *v, i, false);
    }
    next.length = v->length;
    if (exclusive_owner(v->owner) && (v->owner->extent & MANAGED_LIST)) set_managed_count(v->owner, 0);
    replace(v, next);
    return OK;
}

static void compact_ordered(Value v) {
    Swiss *t = swiss(v);
    uint32_t written = 0;
    for (uint32_t i = table_next(t, 0); i < t->used; i = table_next(t, i + 1)) {
        if (written != i) move_entry(v, written, v, i, false);
        ++written;
    }
    t->used = 0;
    reset_control(t);
    for (uint32_t i = 0; i < written; ++i) {
        uint64_t hash = table_hash(t, table_read(v, i, false));
        insert_position(t, table_vacant(t, hash), hash);
    }
}

static void compact_flat(Value v) {
    Swiss *t = swiss(v);
    for (uint32_t i = 0; i < t->used; ++i)
        set_control(t, i, t->control[i] < CTRL_EMPTY ? CTRL_DELETED : CTRL_EMPTY);
    t->deleted = 0;
    for (uint32_t i = 0; i < t->used; ++i) {
        while (t->control[i] == CTRL_DELETED) {
            uint64_t hash = table_hash(t, table_read(v, i, false));
            uint32_t slot = table_vacant(t, hash);
            if (slot != i) {
                bool swap = t->control[slot] == CTRL_DELETED;
                move_entry(v, slot, v, i, swap);
                if (!swap) set_control(t, i, CTRL_EMPTY);
            }
            set_control(t, slot, (unsigned char)(hash >> 57));
        }
    }
}

static int prepare_insert(State *s, Value *v, uint32_t *slot, uint64_t hash) {
    Swiss *t = swiss(*v);
    uint32_t capacity = t->mask + 1;
    if (v->length >= table_limit(capacity)) {
        if (grow(s, v)) return ERROR;
    } else {
        if (detach(s, v)) return ERROR;
        t = swiss(*v);
        bool packed = !(t->type & FLAT_TABLE) && t->used == capacity;
        bool crowded = (uint32_t)v->length + t->deleted >= table_limit(capacity);
        if (!packed && (!crowded || t->control[*slot] == CTRL_DELETED ||
            (t->deleted < capacity / 16 && (uint32_t)v->length + t->deleted < t->mask))) return OK;
        if (t->type & FLAT_TABLE) compact_flat(*v);
        else compact_ordered(*v);
    }
    *slot = table_vacant(swiss(*v), hash);
    return OK;
}

int rt_table_put(State *s, Value *v, Value *key, Value *value, Type type, TableProbe probe) {
    if (!v->owner) return rt_table_first(s, v, key, value, type & ~TABLE_FIXED, 1);
    Swiss *t = swiss(*v);
    uint64_t hash = table_hash(t, *key);
    TableHit hit = v->length ? probe(*v, *key, hash) : (TableHit){(uint32_t)hash & t->mask, UINT32_MAX};
    if (hit.position == UINT32_MAX) {
        if (prepare_insert(s, v, &hit.slot, hash)) return ERROR;
        hit.position = insert_position(swiss(*v), hit.slot, hash);
        write_cell(*v, hit.position, *key, false);
        ++v->length;
    } else if (!table_item(type)) return OK;
    else if (detach(s, v)) return ERROR;
    if (table_item(type)) write_cell(*v, hit.position, *value, true);
    return OK;
}

int rt_table_get(State *s, Value *dst, Value *v, Value *key, unsigned mode, TableProbe probe) {
    uint32_t position = UINT32_MAX;
    if (v->length) position = probe(*v, *key, table_hash(swiss(*v), *key)).position;
    bool found = position != UINT32_MAX;
    if (mode) replace(dst, number(found != (mode == LOOKUP_ABSENT)));
    else if (!found) return failure(s, R_ABSENT);
    else replace(dst, retain(table_read(*v, position, true)));
    return OK;
}

static bool can_empty(Swiss *t, uint32_t slot) {
    unsigned n = 0;
    while (n < 7 && t->control[(slot + n + 1) & t->mask] != CTRL_EMPTY) ++n;
    for (unsigned i = 1; n < 7 && t->control[(slot - i) & t->mask] != CTRL_EMPTY; ++i) ++n;
    return n < 7;
}

int rt_table_remove(State *s, Value *dst, Value *v, Value *key, unsigned discard, TableProbe probe) {
    TableHit hit = {0, UINT32_MAX};
    if (v->length) hit = probe(*v, *key, table_hash(swiss(*v), *key));
    if (hit.position == UINT32_MAX) return discard ? OK : failure(s, R_ABSENT);
    if (detach(s, v)) return ERROR;
    Swiss *t = swiss(*v);
    bool has_value = table_item(t->type) != 0;
    if (!discard) replace(dst, retain(table_read(*v, hit.position, has_value)));
    if (sequence(table_key(t->type))) write_cell(*v, hit.position, (Value){0}, false);
    if (sequence(table_item(t->type))) write_cell(*v, hit.position, (Value){0}, true);
    if (!(t->type & FLAT_TABLE)) table_dead(t)[hit.position / 64] |= UINT64_C(1) << (hit.position % 64);
    if (can_empty(t, hit.slot)) set_control(t, hit.slot, CTRL_EMPTY);
    else {
        ++t->deleted;
        set_control(t, hit.slot, CTRL_DELETED);
    }
    if (!--v->length) {
        reset_control(t);
        if (!(t->type & FLAT_TABLE)) t->used = 0;
    }
    return OK;
}

int rt_table_clear(State *s, Value *dst) {
    (void)s;
    replace(dst, (Value){0});
    return OK;
}

int rt_table_step(State *s, Value *dst, Value *v, Value *cursor) {
    (void)s;
    uint32_t pos = 0;
    bool found = false;
    if (v->length) {
        Swiss *t = swiss(*v);
        pos = table_next(t, (uint32_t)cursor->bits);
        found = pos < t->used;
    }
    cursor->bits = pos + 1;
    replace(dst, number(found));
    return OK;
}

int rt_table_read(State *s, Value *dst, Value *v, Value *cursor, unsigned value) {
    uint32_t pos = (uint32_t)cursor->bits - 1;
    if (!v->owner || pos >= swiss(*v)->used || !table_live(swiss(*v), pos)) return failure(s, P_INDEX);
    replace(dst, retain(table_read(*v, pos, value != 0)));
    return OK;
}

int rt_table_replace(State *s, Value *v, Value *value, Value *cursor) {
    uint32_t pos = (uint32_t)cursor->bits - 1;
    if (!v->owner || pos >= swiss(*v)->used || !table_live(swiss(*v), pos) || !table_item(swiss(*v)->type))
        return failure(s, P_INDEX);
    if (detach(s, v)) return ERROR;
    write_cell(*v, pos, *value, true);
    return OK;
}

int rt_table_collect(State *s, Value *dst, Value *v, Value *unused, unsigned info) {
    (void)unused;
    Type type = instruction_type(info);
    Value out = {0};
    if (allocate_value(s, &out, (size_t)v->length, type)) return ERROR;
    if (v->length) {
        Swiss *t = swiss(*v);
        for (uint32_t i = table_next(t, 0); i < t->used; i = table_next(t, i + 1))
            store_element(&out, out.length++, table_read(*v, i, info & TABLE_VALUES), element(type));
        if (out.stride == sizeof(Value)) set_managed_count(out.owner, (size_t)out.length);
    }
    replace(dst, out);
    return OK;
}

int rt_table_equal(State *s, Value *dst, Value *left, Value *right, unsigned negate, TableProbe probe) {
    (void)s;
    bool same = left->length == right->length;
    if (same && left->length) {
        Swiss *a = swiss(*left), *b = swiss(*right);
        Type type = table_item(a->type);
        for (uint32_t i = table_next(a, 0); i < a->used; i = table_next(a, i + 1)) {
            Value key = table_read(*left, i, false);
            uint32_t at = probe(*right, key, table_hash(b, key)).position;
            if (at == UINT32_MAX || (type && compare_value(type, table_read(*left, i, true),
                                                           table_read(*right, at, true)))) {
                same = false;
                break;
            }
        }
    }
    replace(dst, number(same != (negate != 0)));
    return OK;
}

static int add_all(State *s, Value *dst, Value from, TableProbe probe) {
    if (!from.length) return OK;
    Swiss *t = swiss(from);
    for (uint32_t i = table_next(t, 0); i < t->used; i = table_next(t, i + 1)) {
        Value key = table_read(from, i, false);
        Value value = table_item(t->type) ? table_read(from, i, true) : (Value){0};
        if (rt_table_put(s, dst, &key, &value, t->type, probe)) return ERROR;
    }
    return OK;
}

int rt_table_update(State *s, Value *dst, Value *other, Value *unused, unsigned flags, TableProbe probe) {
    (void)unused;
    (void)flags;
    if (!other->length || dst->owner == other->owner) return OK;
    Value out = retain(*dst);
    if (add_all(s, &out, *other, probe)) {
        release(out);
        return ERROR;
    }
    replace(dst, out);
    return OK;
}

int rt_table_combine(State *s, Value *dst, Value *left, Value *right, unsigned mode, TableProbe probe) {
    Value out = {0};
    if (mode == TABLE_UNION) {
        if (add_all(s, &out, *left, probe) || add_all(s, &out, *right, probe)) {
            release(out);
            return ERROR;
        }
    } else if (left->length) {
        Swiss *t = swiss(*left);
        for (uint32_t i = table_next(t, 0); i < t->used; i = table_next(t, i + 1)) {
            Value key = table_read(*left, i, false);
            bool found = right->length && probe(*right, key, table_hash(swiss(*right), key)).position != UINT32_MAX;
            if (found != (mode == TABLE_INTERSECTION)) continue;
            if (rt_table_put(s, &out, &key, NULL, t->type, probe)) {
                release(out);
                return ERROR;
            }
        }
    }
    replace(dst, out);
    return OK;
}
