#ifndef QS_SWISS_H
#define QS_SWISS_H

#include "runtime.h"
#include "table_layout.h"

typedef struct {
    uint32_t slot, position;
} TableHit;

typedef TableHit (*TableProbe)(Value, Value, uint64_t);

static inline Swiss *swiss(Value v) {
    return (Swiss *)(void *)data(v);
}

static inline uint32_t *table_index(Swiss *t) {
    return (uint32_t *)(void *)(t->control + t->mask + 1 + CTRL_BLOCK);
}

static inline uint64_t *table_dead(Swiss *t) {
    return (uint64_t *)(void *)(table_index(t) + t->mask + 1);
}

static inline bool table_live(Swiss *t, uint32_t i) {
    if (t->type & FLAT_TABLE) return t->control[i] < CTRL_EMPTY;
    return !(table_dead(t)[i / 64] & (UINT64_C(1) << (i % 64)));
}

static inline uint32_t table_position(Swiss *t, uint32_t slot) {
    return t->type & FLAT_TABLE ? slot : table_index(t)[slot];
}

static inline Value table_column(Value v, uint32_t offset, Type type) {
    return (Value){.bits = (uintptr_t)(v.owner->data + offset), .stride = element_bytes(type)};
}

static inline Value table_read(Value v, uint32_t pos, bool value) {
    Swiss *t = swiss(v);
    Type type = value ? table_item(t->type) : table_key(t->type);
    Value column = table_column(v, value ? t->values : t->keys, type);
    return list_value(column, pos, type);
}

static inline void set_control(Swiss *t, uint32_t slot, unsigned char c) {
    t->control[slot] = c;
    if (slot < CTRL_BLOCK) {
        uint32_t capacity = t->mask + 1;
        for (uint32_t i = slot; i < CTRL_BLOCK; i += capacity)
            t->control[capacity + i] = c;
    }
}

uint64_t table_hash(Swiss *t, Value key);
TableHit rt_probe8(Value v, Value key, uint64_t hash);
TableHit rt_probe16(Value v, Value key, uint64_t hash);
TableHit rt_probe32(Value v, Value key, uint64_t hash);
TableHit rt_probe64(Value v, Value key, uint64_t hash);
uint32_t table_vacant(Swiss *t, uint64_t hash);
uint32_t table_next(Swiss *t, uint32_t start);

int rt_table_new(State *s, Value *dst, unsigned reserve, Value *seed, Type type);
int rt_table_first(State *s, Value *dst, Value *key, Value *value, Type type, unsigned reserve);
int rt_table_put(State *s, Value *v, Value *key, Value *value, Type type, TableProbe probe);
int rt_table_get(State *s, Value *dst, Value *v, Value *key, unsigned mode, TableProbe probe);
int rt_table_remove(State *s, Value *dst, Value *v, Value *key, unsigned discard, TableProbe probe);
int rt_table_step(State *s, Value *dst, Value *v, Value *cursor);
int rt_table_read(State *s, Value *dst, Value *v, Value *cursor, unsigned value);
int rt_table_clear(State *s, Value *dst);

#endif
