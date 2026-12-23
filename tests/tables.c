#include "swiss.h"
#include "native_swiss.h"
#include "native_text_table_api.h"
#include "native_text_item_table_api.h"
#include "native_owned_text_table_api.h"
#include "native_owned_text_item_table_api.h"
#include "cpu.h"
#include <assert.h>
#include <string.h>

enum { NKEYS = 271 };

typedef struct {
    uint32_t stamp;
    uint64_t value;
} Reference;

static TableProbe probes[] = {rt_probe8, rt_probe16, rt_probe32, rt_probe64};
static unsigned variants;

void rt_catch(State *, Value *);

static uint64_t roll(uint64_t *state) {
    *state ^= *state << 13;
    *state ^= *state >> 7;
    return *state ^= *state << 17;
}

static void verify_layout(Value v) {
    Swiss *t = swiss(v);
    uint32_t capacity = t->mask + 1;
    assert(capacity >= TABLE_MINIMUM && !(capacity & t->mask));
    assert(v.length <= table_limit(capacity) && t->used <= capacity);
    for (uint32_t i = 0; i < CTRL_BLOCK; ++i) assert(t->control[capacity + i] == t->control[i & t->mask]);
    uint32_t active = 0, deleted = 0;
    for (uint32_t i = 0; i < capacity; ++i) {
        if (t->control[i] == CTRL_EMPTY) continue;
        if (t->control[i] == CTRL_DELETED) {
            ++deleted;
            continue;
        }
        ++active;
        uint32_t position = table_position(t, i);
        assert(position < t->used && table_live(t, position));
        Value key = table_read(v, position, false);
        uint64_t hash = table_hash(t, key);
        assert((hash >> 57) == t->control[i]);
        for (unsigned k = 0; k < variants; ++k) {
            TableHit hit = probes[k](v, key, hash);
            assert(hit.position == position && hit.slot == i);
        }
    }
    assert(active == v.length && deleted == t->deleted && active + deleted < capacity);
}

static void verify_contents(State *s, Value v, Reference *items, bool flat, bool set) {
    bool seen[NKEYS] = {0};
    uint32_t stamp = 0;
    Value found = {0}, cursor = {0}, key = {0}, value = {0};
    uint32_t count = 0;
    for (;;) {
        assert(rt_table_step(s, &found, &v, &cursor) == OK);
        if (!found.bits) break;
        assert(rt_table_read(s, &key, &v, &cursor, 0) == OK);
        assert(key.bits < NKEYS && !seen[key.bits]);
        seen[key.bits] = true;
        assert(items[key.bits].stamp && (flat || items[key.bits].stamp > stamp));
        stamp = items[key.bits].stamp;
        if (!set) {
            assert(rt_table_read(s, &value, &v, &cursor, 1) == OK);
            assert(value.bits == items[key.bits].value);
        }
        ++count;
    }
    assert(count == v.length);
    for (unsigned i = 0; i < NKEYS; ++i) assert(seen[i] == (items[i].stamp != 0));
    verify_layout(v);
}

static void differential(State *s, bool flat, bool set) {
    uint64_t state = UINT64_C(0x4df0c943a7dbbe57) + 2 * flat + set;
    Type type = table_layout(U16, set ? UNKNOWN : U64, flat);
    Reference items[NKEYS] = {0};
    Value v = {0};
    assert(rt_table_new(s, &v, 0, NULL, type) == OK);
    for (uint32_t i = 1; i <= 100000; ++i) {
        uint32_t j = roll(&state) % NKEYS;
        Value key = number(j), value = number(roll(&state)), result = {0};
        bool present = items[j].stamp != 0;
        TableProbe probe = probes[i % variants];
        unsigned operation = roll(&state) % 10;
        if (operation < 4) {
            assert(rt_table_put(s, &v, &key, &value, type, probe) == OK);
            if (!present) items[j].stamp = i;
            items[j].value = value.bits;
        } else if (operation < 7) {
            assert(rt_table_remove(s, &result, &v, &key, !present, probe) == OK);
            if (present) assert(result.bits == (set ? j : items[j].value));
            items[j].stamp = 0;
        } else if (operation < 9 || set) {
            int mode = operation == 7 ? LOOKUP_MEMBER : LOOKUP_ABSENT;
            assert(rt_table_get(s, &result, &v, &key, mode, probe) == OK);
            assert(result.bits == (mode == LOOKUP_MEMBER ? present : !present));
        } else {
            int outcome = rt_table_get(s, &result, &v, &key, LOOKUP_VALUE, probe);
            assert(outcome == (present ? OK : NONE));
            if (present) assert(result.bits == items[j].value);
            else rt_catch(s, NULL);
        }
        if (!(i % 163)) verify_contents(s, v, items, flat, set);
    }
    verify_contents(s, v, items, flat, set);
    release(v);
}

static void collisions(State *s, bool flat) {
    Type type = table_layout(I32, U32, flat);
    Value seed = number(41), v = {0};
    assert(rt_table_new(s, &v, 224, &seed, type | TABLE_FIXED) == OK);
    assert(swiss(v)->mask == 255);
    Value keys[224];
    uint32_t n = 0;
    for (uint32_t i = 0; n < 224; ++i) {
        assert(i < 50000000);
        Value key = number(i);
        uint64_t hash = table_hash(swiss(v), key);
        if ((hash & 255) != 247 || (hash >> 57) != 117) continue;
        keys[n] = key;
        Value value = number(n++);
        assert(rt_table_put(s, &v, &key, &value, type, probes[n % variants]) == OK);
    }
    verify_layout(v);
    for (unsigned step = 0; step < 3; ++step) {
        for (unsigned i = step; i < 224; i += 4) {
            Value result = {0};
            assert(rt_table_remove(s, &result, &v, &keys[i], 0, probes[(i + 1) % variants]) == OK);
            assert(result.bits == i);
        }
        verify_layout(v);
    }
    for (unsigned i = 0; i < 224; ++i) {
        Value value = number(224 - i);
        assert(rt_table_put(s, &v, &keys[i], &value, type, probes[(i + 2) % variants]) == OK);
    }
    verify_layout(v);
    assert(swiss(v)->mask == 255);
    release(v);
}

static void allocation_failures(State *s, bool flat) {
    Type type = table_layout(I32, I32, flat);
    Value v = {0}, key = number(7), value = number(10), out = {0};
    size_t limit = s->limit;
    s->limit = 0;
    assert(rt_table_put(s, &v, &key, &value, type, rt_probe16) == ERROR);
    assert(s->problem == E_MEMORY && !v.owner);
    rt_catch(s, NULL);
    s->limit = limit;
    for (unsigned i = 0; i < 7; ++i) {
        Value item = number(i);
        assert(rt_table_put(s, &v, &item, &value, type, rt_probe16) == OK);
    }
    s->limit = s->heap;
    assert(rt_table_put(s, &v, &key, &value, type, rt_probe16) == ERROR);
    rt_catch(s, NULL);
    assert(v.length == 7);
    verify_layout(v);
    Value copy = retain(v);
    key = number(4);
    value = number(77);
    assert(rt_table_put(s, &v, &key, &value, type, rt_probe8) == ERROR);
    rt_catch(s, NULL);
    assert(rt_table_remove(s, &out, &v, &key, 0, rt_probe16) == ERROR);
    rt_catch(s, NULL);
    assert(v.owner == copy.owner && v.owner->references == 2);
    assert(rt_table_get(s, &out, &v, &key, LOOKUP_VALUE, rt_probe16) == OK && out.bits == 10);
    s->limit = limit;
    assert(rt_table_put(s, &v, &key, &value, type, rt_probe16) == OK && v.owner != copy.owner);
    assert(rt_table_get(s, &out, &v, &key, LOOKUP_VALUE, rt_probe16) == OK && out.bits == 77);
    assert(rt_table_get(s, &out, &copy, &key, LOOKUP_VALUE, rt_probe16) == OK && out.bits == 10);
    release(copy);
    release(v);
}

static void managed_values(State *s, bool flat) {
    Type type = table_layout(STR, STR, flat);
    Value v = {0}, shared = {0};
    for (unsigned i = 0; i < 3000; ++i) {
        Value key = {0}, value = {0};
        assert(!allocate_value(s, &key, 4, STR) && !allocate_value(s, &value, 64, STR));
        key.length = 4;
        value.length = 64;
        __builtin_memcpy(data(key), &i, sizeof(i));
        __builtin_memset(data(value), (int)i, 64);
        assert(rt_table_put(s, &v, &key, &value, type, probes[i % variants]) == OK);
        assert(key.owner->references == 2 && value.owner->references == 2);
        release(key);
        release(value);
        if (i >= 43) {
            unsigned old = i - 43;
            Value expired = bytes(&old, 4), result = {0};
            assert(rt_table_remove(s, &result, &v, &expired, 0, rt_probe8) == OK);
            assert(result.length == 64 && unit(result, 42) == (unsigned char)old);
            release(result);
        }
        if (i == 134) shared = retain(v);
    }
    assert(shared.length == 43 && v.length == 43);
    verify_layout(v);
    verify_layout(shared);
    release(v);
    for (unsigned j = 92; j <= 134; ++j) {
        Value key = bytes(&j, 4), result = {0};
        assert(rt_table_get(s, &result, &shared, &key, 0, rt_probe16) == OK);
        assert(result.length == 64 && unit(result, 5) == (unsigned char)j);
        release(result);
    }
    release(shared);
}

static void managed_deep_copy(State *s, bool flat) {
    Type type = table_layout(STR, LIST | STR, flat);
    Value source = {0}, copy = {0}, key = {0}, list = {0};
    assert(allocate_value(s, &key, 3, STR) == OK);
    key.length = 3;
    __builtin_memcpy(data(key), "key", 3);
    assert(allocate_value(s, &list, 2, LIST | STR) == OK);
    list.length = 2;
    for (int j = 0; j < 2; ++j) {
        Value child = {0};
        assert(allocate_value(s, &child, 3, STR) == OK);
        child.length = 3;
        __builtin_memcpy(data(child), j ? "two" : "one", 3);
        *item(list, j) = child;
        set_managed_count(list.owner, (size_t)j + 1);
    }
    assert(rt_table_put(s, &source, &key, &list, type, rt_probe16) == OK);
    release(key);
    release(list);
    assert(rt_clone_owned_table(s, &copy, &source, type) == OK);
    assert(source.owner != copy.owner && copy.length == source.length);
    uint32_t pos = table_next(swiss(source), 0);
    Value old_key = table_read(source, pos, false), new_key = table_read(copy, pos, false);
    Value old_list = table_read(source, pos, true), new_list = table_read(copy, pos, true);
    assert(old_key.owner != new_key.owner && old_list.owner != new_list.owner);
    assert(compare_value(STR, old_key, new_key) == 0);
    for (int j = 0; j < 2; ++j) {
        Value original = *item(old_list, j), clone = *item(new_list, j);
        assert(original.owner != clone.owner && compare_value(STR, original, clone) == 0);
        assert(exclusive_owner(original.owner) && exclusive_owner(clone.owner));
    }
    data(*item(new_list, 0))[0] = 'X';
    assert(data(*item(old_list, 0))[0] == 'o');
    Allocation *before = copy.owner;
    size_t old_heap = s->heap, old_limit = s->limit;
    // Permit a table-sized allocation, then forbid the first child clone.
    s->limit = s->heap + allocated_bytes(source.owner);
    assert(rt_clone_owned_table(s, &copy, &source, type) == ERROR);
    rt_catch(s, NULL);
    assert(copy.owner == before && s->heap == old_heap);
    assert(data(*item(table_read(copy, pos, true), 0))[0] == 'X');
    s->limit = old_limit;
    release(source);
    release(copy);
}

static void wide_views(State *s) {
    Type type = table_layout(UTF16, U8, true);
    uint16_t text[256], interleaved[512], reverse[256];
    for (unsigned i = 0; i < 256; ++i)
        text[i] = interleaved[i * 2] = reverse[255 - i] = (uint16_t)(i * 251u);
    Value v = {0};
    for (unsigned n = 0; n < 256; ++n) {
        Value key = bytes(text, n), value = number(n);
        key.stride = 2;
        assert(rt_table_put(s, &v, &key, &value, type, rt_probe16) == OK);
        Value sparse = bytes(interleaved, n), backward = bytes(reverse + 255, n), result = {0};
        sparse.stride = 4;
        backward.stride = -2;
        assert(rt_table_get(s, &result, &v, &sparse, 0, rt_probe8) == OK && result.bits == n);
        assert(rt_table_get(s, &result, &v, &backward, 0, rt_probe16) == OK && result.bits == n);
    }
    verify_layout(v);
    release(v);
}

static void text_views(State *s) {
    Type type = table_layout(STR, U8, false);
    unsigned char text[256], interleaved[512], reverse[256];
    for (unsigned i = 0; i < 256; ++i) text[i] = interleaved[i * 2] = reverse[255 - i] = (unsigned char)i;
    Value v = {0};
    for (unsigned n = 0; n < 256; ++n) {
        Value key = bytes(text, n), value = number(n);
        assert(rt_table_put(s, &v, &key, &value, type, rt_probe16) == OK);
        Value double_stride = bytes(interleaved, n), backward = bytes(reverse + 255, n);
        double_stride.stride = 2;
        backward.stride = -1;
        Value result = {0};
        assert(rt_table_get(s, &result, &v, &double_stride, 0, rt_probe8) == OK && result.bits == n);
        assert(rt_table_get(s, &result, &v, &backward, 0, rt_probe16) == OK && result.bits == n);
    }
    verify_layout(v);
    release(v);
}

static NativeProbe native_probes[] = {rt_native_probe8, rt_native_probe16, rt_native_probe32, rt_native_probe64};

static void verify_native_contents(State *s, const PackedList *v, Type type, Reference *items) {
    bool seen[NKEYS] = {0};
    uint32_t stamp = 0, count = 0;
    uint64_t cursor = 0;
    for (;;) {
        NativeTableStep step = rt_step_unique_table(v, cursor, type);
        cursor = step.cursor;
        if (!step.found) break;
        NativeTableResult key = rt_read_unique_table(s, v, cursor, type);
        assert(key.status == OK && key.bits < NKEYS && !seen[key.bits]);
        seen[key.bits] = true;
        assert(items[key.bits].stamp && ((type & FLAT_TABLE) || items[key.bits].stamp > stamp));
        stamp = items[key.bits].stamp;
        if (table_item(type)) {
            NativeTableResult value = rt_read_unique_table(s, v, cursor, type | (UINT64_C(1) << 32));
            assert(value.status == OK && value.bits == items[key.bits].value);
        }
        ++count;
    }
    assert(count == v->length);
    for (unsigned i = 0; i < NKEYS; ++i) assert(seen[i] == (items[i].stamp != 0));
    if (!v->allocation) {assert(!count); return;}
    Swiss *t = native_swiss(v);
    uint32_t capacity = t->mask + 1, active = 0, deleted = 0;
    assert(!t->type && !(v->allocation->extent & MANAGED_LIST));
    assert(capacity >= TABLE_MINIMUM && !(capacity & t->mask) && v->length <= table_limit(capacity));
    assert(t->used <= capacity);
    for (uint32_t i = 0; i < CTRL_BLOCK; ++i) assert(t->control[capacity + i] == t->control[i & t->mask]);
    for (uint32_t i = 0; i < capacity; ++i) {
        if (t->control[i] == CTRL_EMPTY) continue;
        if (t->control[i] == CTRL_DELETED) {++deleted; continue;}
        ++active;
        uint32_t position = type & FLAT_TABLE ? i : table_index(t)[i];
        assert(position < t->used && native_table_live(t, type, position));
        uint64_t key = native_table_read(t, type, position, false);
        uint64_t hash = native_table_hash(t, type, key);
        assert((hash >> 57) == t->control[i]);
        for (unsigned k = 0; k < variants; ++k) {
            TableHit hit = native_probes[k](t, type, key, hash);
            assert(hit.position == position && hit.slot == i);
        }
    }
    assert(active == v->length && deleted == t->deleted && active + deleted < capacity);
}

static void native_differential(State *s, bool flat, bool set) {
    uint64_t state = UINT64_C(0x4df0c943a7dbbe57) + 2 * flat + set;
    Type type = table_layout(U16, set ? UNKNOWN : U64, flat);
    Reference items[NKEYS] = {0};
    PackedList v = {0};
    for (uint32_t i = 1; i <= 100000; ++i) {
        uint32_t j = roll(&state) % NKEYS;
        uint64_t value = roll(&state);
        bool present = items[j].stamp != 0;
        NativeProbe probe = native_probes[i % variants];
        unsigned operation = roll(&state) % 10;
        if (operation < 4) {
            assert(rt_put_unique_table(s, &v, j, value, type, probe) == OK);
            if (!present) items[j].stamp = i;
            items[j].value = value;
        } else if (operation < 7) {
            NativeTableResult result = rt_remove_unique_table(s, &v, j, type | ((uint64_t)!present << 32), probe);
            assert(result.status == OK);
            if (present) assert(result.bits == (set ? j : items[j].value));
            items[j].stamp = 0;
        } else if (operation < 9 || set) {
            unsigned mode = operation == 7 ? LOOKUP_MEMBER : LOOKUP_ABSENT;
            NativeTableResult result = rt_get_unique_table(s, &v, j, type | ((uint64_t)mode << 32), probe);
            assert(result.status == OK && result.bits == (mode == LOOKUP_MEMBER ? present : !present));
        } else {
            NativeTableResult result = rt_get_unique_table(s, &v, j, type, probe);
            assert(result.status == (present ? OK : NONE));
            if (present) assert(result.bits == items[j].value);
            else rt_catch(s, NULL);
        }
        if (!(i % 163)) verify_native_contents(s, &v, type, items);
    }
    verify_native_contents(s, &v, type, items);
    rt_drop_unique_packed(&v);
    assert(!v.allocation && !v.length);
}

static void native_allocation_failures(State *s, bool flat) {
    PackedList v = {0};
    Type type = table_layout(I32, U32, flat);
    unsigned limit = s->limit;
    for (unsigned i = 0; i < 7; ++i)
        assert(rt_put_unique_table(s, &v, i, i * 2, type, rt_native_probe16) == OK);
    Allocation *owner = v.allocation;
    s->limit = s->heap;
    assert(rt_put_unique_table(s, &v, 7, 14, type, rt_native_probe16) == ERROR);
    rt_catch(s, NULL);
    assert(v.length == 7 && v.allocation == owner);
    assert(rt_put_unique_table(s, &v, 3, 100, type, rt_native_probe16) == OK);
    NativeTableResult read = rt_get_unique_table(s, &v, 3, type, rt_native_probe8);
    assert(read.status == OK && read.bits == 100);
    read = rt_remove_unique_table(s, &v, 3, type, rt_native_probe16);
    assert(read.status == OK && read.bits == 100 && v.length == 6);
    read = rt_get_unique_table(s, &v, 3, type, rt_native_probe16);
    assert(read.status == NONE);
    rt_catch(s, NULL);
    s->limit = limit;
    rt_drop_unique_packed(&v);
    type = table_layout(F32, F64, flat);
    assert(rt_put_unique_table(s, &v, bits_real(-0.0), bits_real(1.25), type, rt_native_probe16) == OK);
    assert(rt_put_unique_table(s, &v, bits_real(0.0), bits_real(2.5), type, rt_native_probe8) == OK);
    assert(v.length == 1);
    read = rt_get_unique_table(s, &v, bits_real(-0.0), type, rt_native_probe16);
    assert(read.status == OK && real_bits(read.bits) == 2.5);
    rt_drop_unique_packed(&v);
}

static void native_copy_update_algebra(State *s, bool flat) {
    Type type = table_layout(U16, U64, flat);
    PackedList a = {0}, b = {0}, copy = {0};
    for (unsigned i = 1; i <= 7; ++i)
        assert(rt_put_unique_table(s, &a, i, i * 2, type, rt_native_probe16) == OK);
    assert(rt_put_unique_table(s, &b, 3, 999, type, rt_native_probe16) == OK);
    Allocation *owner = a.allocation;
    size_t limit = s->limit;
    s->limit = s->heap;
    // Updating a present key in a full table cannot allocate or detach.
    assert(rt_update_unique_table(s, &a, &b, type, rt_native_probe16) == OK && a.allocation == owner);
    NativeTableResult read = rt_get_unique_table(s, &a, 3, type, rt_native_probe8);
    assert(read.status == OK && read.bits == 999);
    s->limit = limit;
    assert(rt_put_unique_table(s, &b, 8, 16, type, rt_native_probe16) == OK);
    s->limit = s->heap;
    assert(rt_update_unique_table(s, &a, &b, type, rt_native_probe16) == ERROR);
    rt_catch(s, NULL);
    assert(a.length == 7 && a.allocation == owner);
    read = rt_get_unique_table(s, &a, 3, type, rt_native_probe16);
    assert(read.status == OK && read.bits == 999);
    assert(rt_clone_unique_table(s, &copy, &a, type) == ERROR && !copy.allocation);
    rt_catch(s, NULL);
    s->limit = limit;
    assert(rt_clone_unique_table(s, &copy, &a, type) == OK && copy.allocation != a.allocation);
    assert(rt_equal_unique_table(&a, &copy, type, type, 0, rt_native_probe16));
    assert(rt_update_unique_table(s, &a, &b, type, rt_native_probe16) == OK && a.length == 8);
    assert(!rt_equal_unique_table(&a, &copy, type, type, 0, rt_native_probe16));
    assert(rt_update_unique_table(s, &a, &a, type, rt_native_probe16) == OK && a.length == 8);
    rt_drop_unique_packed(&a);
    rt_drop_unique_packed(&b);
    rt_drop_unique_packed(&copy);
    type = table_layout(U16, UNKNOWN, flat);
    for (unsigned i = 0; i < 100; ++i) assert(rt_put_unique_table(s, &a, i, 0, type, rt_native_probe16) == OK);
    for (unsigned i = 50; i < 150; ++i) assert(rt_put_unique_table(s, &b, i, 0, type, rt_native_probe16) == OK);
    for (unsigned mode = TABLE_UNION; mode <= TABLE_DIFFERENCE; ++mode) {
        assert(rt_combine_unique_table(s, &copy, &a, &b, type | ((uint64_t)mode << 32), rt_native_probe16) == OK);
        assert(copy.length == (mode == TABLE_UNION ? 150 : 50));
        for (unsigned i = 0; i < 150; ++i) {
            bool expected = mode == TABLE_UNION || (mode == TABLE_INTERSECTION ? i >= 50 && i < 100 : i < 50);
            read = rt_get_unique_table(s, &copy, i, type | ((uint64_t)LOOKUP_MEMBER << 32), rt_native_probe8);
            assert(read.status == OK && read.bits == expected);
        }
    }
    rt_drop_unique_packed(&a);
    rt_drop_unique_packed(&b);
    rt_drop_unique_packed(&copy);
}

static void native_collect_columns(State *s, bool flat) {
    Type type = table_layout(U16, I64, flat);
    PackedList table = {0}, keys = {0}, values = {0};
    for (unsigned i = 0; i < 100; ++i)
        assert(rt_put_unique_table(s, &table, i, (uint64_t)-(int64_t)i, type, rt_native_probe16) == OK);
    for (unsigned i = 0; i < 100; i += 3)
        assert(rt_remove_unique_table(s, &table, i, type, rt_native_probe16).status == OK);
    assert(rt_collect_unique_table(s, &keys, &table, type, 0) == OK);
    assert(rt_collect_unique_table(s, &values, &table, type, 1) == OK);
    assert(keys.length == table.length && keys.length == values.length);
    assert(keys.allocation != table.allocation && values.allocation != table.allocation);
    uint64_t cursor = 0, index = 0;
    for (;;) {
        NativeTableStep step = rt_step_unique_table(&table, cursor, type);
        cursor = step.cursor;
        if (!step.found) break;
        uint64_t key = rt_read_unique_table(s, &table, cursor, type).bits;
        uint64_t value = rt_read_unique_table(s, &table, cursor, type | (UINT64_C(1)<<32)).bits;
        assert(scalar_cell_bits(keys.allocation->data + index * 2, U16) == key);
        assert(scalar_cell_bits(values.allocation->data + index * 8, I64) == value);
        ++index;
    }
    assert(index == keys.length);
    Allocation *saved = keys.allocation;
    size_t limit = s->limit;
    s->limit = s->heap;
    assert(rt_collect_unique_table(s, &keys, &table, type, 0) == ERROR && keys.allocation == saved);
    rt_catch(s, NULL);
    s->limit = limit;
    rt_drop_unique_packed(&table);
    rt_drop_unique_packed(&keys);
    rt_drop_unique_packed(&values);
}

typedef struct {
    size_t length;
    unsigned char data[72];
} StaticKey;

static void static_text_differential(State *s, bool flat, bool wide, bool set) {
    enum { COUNT = 100 };
    StaticKey keys[COUNT] = {0}, equal[COUNT] = {0};
    Reference items[COUNT] = {0};
    Type type = table_layout(wide ? UTF16 : STR, set ? UNKNOWN : U64, flat);
    NativeProbe probes_text[] = {rt_native_text_probe8, rt_native_text_probe16,
                                 rt_native_text_probe32, rt_native_text_probe64};
    uint64_t rng = UINT64_C(0xf17e31b3c7) + flat + 2 * wide + 4 * set;
    for (unsigned j = 0; j < COUNT; ++j) {
        keys[j].length = j ? 1 + j % 35 : 0;
        size_t bytes = keys[j].length * (wide ? 2 : 1);
        for (size_t k = 0; k < bytes; ++k) keys[j].data[k] = (unsigned char)(j ^ (13 * k));
        equal[j] = keys[j];
    }
    PackedList table = {0}, clone = {0};
    for (uint32_t i = 1; i <= 20000; ++i) {
        uint32_t j = roll(&rng) % COUNT;
        uint64_t key = (uintptr_t)(i & 1 ? &keys[j] : &equal[j]);
        uint64_t value = roll(&rng);
        bool present = items[j].stamp != 0;
        NativeProbe probe = probes_text[i % variants];
        unsigned operation = roll(&rng) % 10;
        if (operation < 4) {
            assert(rt_put_static_text_table(s, &table, key, value, type, probe) == OK);
            if (!present) items[j].stamp = i;
            items[j].value = value;
        } else if (operation < 7) {
            NativeTableResult result = rt_remove_static_text_table(s, &table, key, type | ((uint64_t)!present << 32), probe);
            assert(result.status == OK);
            if (present && !set) assert(result.bits == items[j].value);
            items[j].stamp = 0;
        } else if (operation < 9 || set) {
            unsigned mode = operation == 7 ? LOOKUP_MEMBER : LOOKUP_ABSENT;
            NativeTableResult result = rt_get_static_text_table(s, &table, key, type | ((uint64_t)mode << 32), probe);
            assert(result.status == OK && result.bits == (mode == LOOKUP_MEMBER ? present : !present));
        } else {
            NativeTableResult result = rt_get_static_text_table(s, &table, key, type, probe);
            assert(result.status == (present ? OK : NONE));
            if (present) assert(result.bits == items[j].value);
            else rt_catch(s, NULL);
        }
        if (!(i % 173) && table.allocation) {
            assert(native_swiss(&table)->type == 0);
            TableStorage expected = native_text_table_storage(type, native_swiss(&table)->mask + 1);
            assert(native_swiss(&table)->keys == expected.keys && native_swiss(&table)->values == expected.values);
            size_t count = 0;
            for (unsigned k = 0; k < COUNT; ++k) {
                bool expected_present = items[k].stamp != 0;
                count += expected_present;
                for (unsigned p = 0; p < variants; ++p) {
                    NativeTableResult result = rt_get_static_text_table(s, &table, (uintptr_t)&equal[k],
                        type | ((uint64_t)LOOKUP_MEMBER << 32), probes_text[p]);
                    assert(result.status == OK && result.bits == expected_present);
                }
            }
            assert(table.length == count);
        }
    }
    if (!set) {
        PackedList small = {0};
        for (unsigned j = 0; j < 7; ++j)
            assert(rt_put_static_text_table(s, &small, (uintptr_t)&keys[j], j, type, probes_text[0]) == OK);
        Allocation *owner = small.allocation;
        size_t limit = s->limit;
        s->limit = s->heap;
        assert(rt_put_static_text_table(s, &small, (uintptr_t)&keys[7], 7, type, probes_text[0]) == ERROR);
        rt_catch(s, NULL);
        assert(small.length == 7 && small.allocation == owner);
        assert(rt_put_static_text_table(s, &small, (uintptr_t)&equal[3], 99, type, probes_text[0]) == OK);
        NativeTableResult result = rt_get_static_text_table(s, &small, (uintptr_t)&keys[3], type, probes_text[0]);
        assert(result.status == OK && result.bits == 99);
        s->limit = limit;
        rt_drop_unique_packed(&small);
    }
    PackedList column = {0};
    assert(rt_collect_static_text_keys(s, &column, &table, type, 0) == OK);
    assert(column.length == table.length);
    assert(!column.length || column.allocation != table.allocation);
    if (column.length) {
        Swiss *t = native_swiss(&table);
        size_t written = 0;
        for (uint32_t j = native_table_next(t, type, 0); j < t->used; j = native_table_next(t, type, j + 1)) {
            uintptr_t expected, actual;
            __builtin_memcpy(&expected, (unsigned char *)t + t->keys + (size_t)j * sizeof(expected), sizeof(expected));
            __builtin_memcpy(&actual, column.allocation->data + written * sizeof(actual), sizeof(actual));
            assert(expected == actual);
            ++written;
        }
        assert(written == column.length);
    }
    assert(rt_clone_static_text_table(s, &clone, &table, type) == OK);
    assert(rt_equal_static_text_table(&table, &clone, type, type, 0, probes_text[0]));
    if (set) {
        PackedList merged = {0};
        assert(rt_combine_static_text_table(s, &merged, &table, &clone,
            type | ((uint64_t)TABLE_DIFFERENCE << 32), probes_text[0]) == OK && !merged.length);
        rt_drop_unique_packed(&merged);
    } else assert(rt_update_static_text_table(s, &table, &clone, type, probes_text[0]) == OK);
    rt_drop_unique_packed(&clone);
    rt_drop_unique_packed(&table);
    // The immutable key headers outlive the original table allocation.
    for (size_t j = 0; j < column.length; ++j) {
        uintptr_t address;
        __builtin_memcpy(&address, column.allocation->data + j * sizeof(address), sizeof(address));
        const StaticKey *key = (const StaticKey *)address;
        assert(key->length <= 35);
    }
    rt_drop_unique_packed(&column);
}

static unsigned char *owned_test_header(State *s, const StaticKey *key, bool wide) {
    size_t width = wide ? 2 : 1;
    size_t bytes = TEXT_PREFIX + (key->length + 1) * width;
    Allocation *owner = acquire_unique(s, bytes);
    assert(owner);
    __builtin_memcpy(owner->data, &key->length, TEXT_PREFIX);
    __builtin_memcpy(owner->data + TEXT_PREFIX, key->data, (key->length + 1) * width);
    return owner->data;
}

static void owned_text_table_differential(State *s, bool flat, bool wide, bool set) {
    enum { COUNT = 80 };
    StaticKey keys[COUNT] = {0};
    Reference items[COUNT] = {0};
    Type type = table_layout(wide ? UTF16 : STR, set ? UNKNOWN : U64, flat);
    NativeProbe probes_text[] = {rt_native_owned_text_probe8, rt_native_owned_text_probe16,
                                 rt_native_owned_text_probe32, rt_native_owned_text_probe64};
    uint64_t rng = UINT64_C(0x42cbfe31b7) + flat + 2 * wide + 4 * set;
    for (unsigned j = 0; j < COUNT; ++j) {
        keys[j].length = j ? 1 + j % 33 : 0;
        for (size_t k = 0; k < keys[j].length * (wide ? 2 : 1); ++k)
            keys[j].data[k] = (unsigned char)(j ^ (7 * k));
    }
    PackedList table = {0}, clone = {0};
    size_t initial = s->heap;
    for (uint32_t i = 1; i <= 12000; ++i) {
        uint32_t j = roll(&rng) % COUNT;
        uint64_t query = (uintptr_t)&keys[j];
        uint64_t value = roll(&rng);
        bool present = items[j].stamp != 0;
        NativeProbe probe = probes_text[i % variants];
        unsigned action = roll(&rng) % 10;
        if (action < 5) {
            unsigned char *header = j ? owned_test_header(s, &keys[j], wide) : NULL;
            assert(rt_put_native_owned_text_table(s, &table, &header, value, type, probe) == OK && !header);
            if (!present) items[j].stamp = i;
            items[j].value = value;
        } else if (action < 7) {
            NativeTableResult result = rt_remove_native_owned_text_table(s, &table, query,
                type | ((uint64_t)!present << 32), probe);
            assert(result.status == OK);
            if (present && !set) assert(result.bits == items[j].value);
            items[j].stamp = 0;
        } else {
            NativeTableResult result = rt_get_native_owned_text_table(s, &table, query,
                type | ((uint64_t)LOOKUP_MEMBER << 32), probe);
            assert(result.status == OK && result.bits == present);
        }
        if (!(i % 191) && table.allocation) {
            size_t count = 0;
            for (unsigned k = 0; k < COUNT; ++k) {
                count += items[k].stamp != 0;
                NativeTableResult result = rt_get_native_owned_text_table(s, &table, (uintptr_t)&keys[k],
                    type | ((uint64_t)LOOKUP_MEMBER << 32), probe);
                assert(result.status == OK && result.bits == (items[k].stamp != 0));
            }
            assert(count == table.length && native_swiss(&table)->type == 0);
        }
    }
    assert(rt_clone_native_owned_text_table(s, &clone, &table, type) == OK);
    assert(rt_equal_native_owned_text_table(&table, &clone, type, type, 0, probes_text[0]));
    if (table.length) {
        Allocation *before = clone.allocation;
        size_t old_heap = s->heap, old_limit = s->limit;
        s->limit = s->heap + allocated_bytes(table.allocation);
        assert(rt_clone_native_owned_text_table(s, &clone, &table, type) == ERROR);
        rt_catch(s, NULL);
        assert(clone.allocation == before && s->heap == old_heap);
        s->limit = old_limit;
    }
    rt_drop_native_owned_text_table(&clone, type);
    rt_drop_native_owned_text_table(&table, type);
    assert(s->heap == initial);
    // At the seven-entry growth boundary, allocation failure must not
    // consume the incoming key; replacing a duplicate consumes exactly it.
    for (unsigned j = 1; j <= 7; ++j) {
        unsigned char *header = owned_test_header(s, &keys[j], wide);
        assert(rt_put_native_owned_text_table(s, &table, &header, j, type, probes_text[0]) == OK && !header);
    }
    unsigned char *header = owned_test_header(s, &keys[8], wide), *saved = header;
    size_t limit = s->limit;
    s->limit = s->heap;
    assert(rt_put_native_owned_text_table(s, &table, &header, 8, type, probes_text[0]) == ERROR);
    rt_catch(s, NULL);
    assert(header == saved && table.length == 7);
    rt_drop_unique_whole_text(&header);
    s->limit = limit;
    header = owned_test_header(s, &keys[3], wide);
    s->limit = s->heap;
    assert(rt_put_native_owned_text_table(s, &table, &header, 99, type, probes_text[0]) == OK && !header);
    assert(table.length == 7);
    s->limit = limit;
    rt_move_native_owned_text_table(&clone, &table, type);
    assert(!table.allocation && clone.length == 7);
    rt_drop_native_owned_text_table(&clone, type);
    assert(s->heap == initial);
}

static void static_text_item_differential(State *s, bool flat, bool wide) {
    enum { COUNT = 100 };
    size_t initial = s->heap;
    StaticKey texts[COUNT] = {0}, equivalent[COUNT] = {0};
    uintptr_t expected[COUNT] = {0};
    Type type = table_layout(I32, wide ? UTF16 : STR, flat);
    uint64_t rng = UINT64_C(0x5546b7ca01) + flat + 2 * wide;
    for (unsigned j = 0; j < COUNT; ++j) {
        texts[j].length = j % 35;
        for (size_t k = 0; k < texts[j].length * (wide ? 2 : 1); ++k)
            texts[j].data[k] = (unsigned char)(j ^ (13 * k));
        equivalent[j] = texts[j];
    }
    PackedList table = {0}, clone = {0}, column = {0};
    for (unsigned step = 0; step < 20000; ++step) {
        unsigned key = roll(&rng) % COUNT, item = roll(&rng) % COUNT;
        uintptr_t header = (uintptr_t)&texts[item];
        NativeProbe probe = native_probes[step % variants];
        unsigned action = roll(&rng) % 10;
        if (action < 5) {
            assert(rt_put_static_item_table(s, &table, key, header, type, probe) == OK);
            expected[key] = header;
        } else if (action < 7) {
            NativeTableResult result = rt_remove_static_item_table(s, &table, key,
                type | ((uint64_t)!expected[key] << 32), probe);
            assert(result.status == OK);
            assert(!expected[key] || result.bits == expected[key]);
            expected[key] = 0;
        } else {
            NativeTableResult result = rt_get_static_item_table(s, &table, key, type, probe);
            assert(result.status == (expected[key] ? OK : NONE));
            if (expected[key]) assert(result.bits == expected[key]);
            else rt_catch(s, NULL);
        }
        if (step % 257 == 0) {
            size_t count = 0;
            for (unsigned j = 0; j < COUNT; ++j) {
                NativeTableResult result = rt_get_static_item_table(s, &table, j, type, probe);
                if (expected[j]) {
                    assert(result.status == OK && result.bits == expected[j]);
                    ++count;
                } else {
                    assert(result.status == NONE);
                    rt_catch(s, NULL);
                }
            }
            assert(count == table.length);
            if (count) {
                Swiss *t = native_swiss(&table);
                TableStorage storage = native_text_item_table_storage(type, t->mask + 1);
                assert(storage.keys == t->keys && storage.values == t->values && !storage.header);
            }
        }
    }
    assert(rt_clone_static_item_table(s, &clone, &table, type) == OK);
    assert(rt_equal_static_item_table(&table, &clone, type, type, 0, native_probes[0]));
    for (unsigned j = 0; j < COUNT; ++j) if (expected[j]) {
        size_t index = ((StaticKey *)expected[j]) - texts;
        assert(rt_put_static_item_table(s, &clone, j, (uintptr_t)&equivalent[index], type, native_probes[0]) == OK);
    }
    assert(rt_equal_static_item_table(&table, &clone, type, type, 0, native_probes[0]));
    assert(rt_update_static_item_table(s, &table, &clone, type, native_probes[0]) == OK);
    assert(rt_collect_static_text_items(s, &column, &table, type, 1) == OK);
    assert(column.length == table.length);
    if (column.length) {
        Swiss *t = native_swiss(&table);
        size_t n = 0;
        for (uint32_t j = native_table_next(t, type, 0); j < t->used; j = native_table_next(t, type, j + 1)) {
            uintptr_t header;
            __builtin_memcpy(&header, column.allocation->data + n * sizeof(header), sizeof(header));
            NativeTableResult result = rt_read_static_item_table(s, &table, j + 1, type | (UINT64_C(1) << 32));
            assert(result.status == OK && result.bits == header);
            ++n;
        }
        assert(n == column.length);
    }
    rt_drop_unique_packed(&clone);
    rt_drop_unique_packed(&table);
    rt_drop_unique_packed(&column);
    assert(s->heap == initial);
}

static void owned_text_item_differential(State *s, bool flat, bool wide) {
    enum { COUNT = 73 };
    size_t initial = s->heap;
    StaticKey texts[COUNT] = {0};
    unsigned expected[COUNT] = {0}; // zero is absent, otherwise literal index + 1
    Type type = table_layout(I32, wide ? UTF16 : STR, flat);
    uint64_t rng = UINT64_C(0x42fc7a219a) + flat + 2 * wide;
    for (unsigned j = 0; j < COUNT; ++j) {
        texts[j].length = j % 35;
        for (size_t k = 0; k < texts[j].length * (wide ? 2 : 1); ++k)
            texts[j].data[k] = (unsigned char)(j ^ (13 * k));
    }
    PackedList table = {0}, clone = {0};
    unsigned char *popped = NULL;
    for (unsigned step = 0; step < 12000; ++step) {
        unsigned key = roll(&rng) % COUNT, item = roll(&rng) % COUNT;
        NativeProbe probe = native_probes[step % variants];
        unsigned action = roll(&rng) % 10;
        if (action < 5) {
            unsigned char *header = owned_test_header(s, &texts[item], wide);
            assert(rt_put_native_owned_item_table(s, &table, key, &header, type, probe) == OK && !header);
            expected[key] = item + 1;
        } else if (action < 7) {
            bool present = expected[key] != 0;
            assert(rt_remove_native_owned_item_table(s, &table, key,
                type | ((uint64_t)!present << 32), probe, &popped) == OK);
            if (present) {
                StaticKey *text = &texts[expected[key] - 1];
                assert(whole_text_length(popped) == text->length);
                assert(!text->length || !memcmp(whole_text_chars(popped), text->data, text->length * (wide ? 2 : 1)));
                rt_drop_unique_whole_text(&popped);
            }
            expected[key] = 0;
        } else {
            NativeTableResult result = rt_get_static_item_table(s, &table, key, type, probe);
            assert(result.status == (expected[key] ? OK : NONE));
            if (expected[key]) {
                StaticKey *text = &texts[expected[key] - 1];
                unsigned char *header = (unsigned char *)(uintptr_t)result.bits;
                assert(whole_text_length(header) == text->length);
                assert(!text->length || !memcmp(whole_text_chars(header), text->data, text->length * (wide ? 2 : 1)));
            } else rt_catch(s, NULL);
        }
        if (step % 211 == 0 && table.length) {
            Swiss *t = native_swiss(&table);
            uint32_t pos = native_table_next(t, type, 0);
            unsigned key_at = native_table_read(t, type, pos, false);
            unsigned char *header = owned_test_header(s, &texts[item], wide);
            assert(rt_replace_native_owned_item_table(s, &table, &header, pos + 1, type) == OK && !header);
            expected[key_at] = item + 1;
        }
    }
    assert(rt_clone_native_owned_item_table(s, &clone, &table, type) == OK);
    assert(rt_equal_static_item_table(&table, &clone, type, type, 0, native_probes[0]));
    for (unsigned j = 0; j < COUNT; ++j) if (expected[j]) {
        NativeTableResult a = rt_get_static_item_table(s, &table, j, type, native_probes[0]);
        NativeTableResult b = rt_get_static_item_table(s, &clone, j, type, native_probes[0]);
        assert(a.status == OK && b.status == OK);
        assert(!a.bits || a.bits != b.bits);
    }
    if (table.length) {
        size_t limit = s->limit, heap = s->heap;
        Allocation *old = clone.allocation;
        s->limit = s->heap;
        assert(rt_clone_native_owned_item_table(s, &clone, &table, type) == ERROR);
        rt_catch(s, NULL);
        assert(clone.allocation == old && s->heap == heap);
        s->limit = limit;
    }
    rt_drop_native_owned_item_table(&table, type);
    rt_drop_native_owned_item_table(&clone, type);
    assert(s->heap == initial);
    for (unsigned j = 1; j <= 7; ++j) {
        unsigned char *header = owned_test_header(s, &texts[j], wide);
        assert(rt_put_native_owned_item_table(s, &table, j, &header, type, native_probes[0]) == OK && !header);
    }
    unsigned char *header = owned_test_header(s, &texts[8], wide), *saved = header;
    size_t limit = s->limit;
    s->limit = s->heap;
    assert(rt_put_native_owned_item_table(s, &table, 8, &header, type, native_probes[0]) == ERROR);
    rt_catch(s, NULL);
    assert(header == saved && table.length == 7);
    rt_drop_unique_whole_text(&header);
    s->limit = limit;
    header = owned_test_header(s, &texts[3], wide);
    s->limit = s->heap;
    assert(rt_put_native_owned_item_table(s, &table, 3, &header, type, native_probes[0]) == OK && !header);
    s->limit = limit;
    rt_move_native_owned_item_table(&clone, &table, type);
    assert(!table.allocation && clone.length == 7);
    rt_drop_native_owned_item_table(&clone, type);
    assert(s->heap == initial);
}

void table_tests(State *s) {
    size_t initial = s->heap;
    unsigned features = cpu_facilities();
    variants = features & CPU_HAS_AVX2 ? 3 : 2;
    if (variants == 3 && (features & CPU_HAS_AVX512BW)) variants = 4;
    text_views(s);
    wide_views(s);
    for (unsigned i = 0; i < 2; ++i) {
        differential(s, i, false);
        differential(s, i, true);
        collisions(s, i);
        allocation_failures(s, i);
        managed_values(s, i);
        managed_deep_copy(s, i);
        native_differential(s, i, false);
        native_differential(s, i, true);
        native_allocation_failures(s, i);
        native_copy_update_algebra(s, i);
        native_collect_columns(s, i);
        for (unsigned wide = 0; wide < 2; ++wide) {
            static_text_item_differential(s, i, wide);
            owned_text_item_differential(s, i, wide);
            static_text_differential(s, i, wide, false);
            static_text_differential(s, i, wide, true);
            owned_text_table_differential(s, i, wide, false);
            owned_text_table_differential(s, i, wide, true);
        }
    }
    assert(s->heap == initial);
}
