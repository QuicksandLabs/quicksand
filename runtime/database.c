#include "runtime.h"

enum { DB_COMPOSED = DB_KINDS + 1 };

typedef struct {
    Entry predicate;
    size_t stack;
} Condition;

typedef struct {
    Value original;
    Condition extra[];
} Conditions;

static unsigned rights(const Value *v) {
    return (unsigned)v->stride & 255;
}

static Value *cells(const Value *db) {
    return (Value *)(void *)(db->owner->data + MANAGED_PREFIX);
}

static Conditions *conditions(const Value *v) {
    return (Conditions *)(void *)cells(v);
}

static const Value *original(const Value *handle) {
    return rights(handle) == DB_COMPOSED ? &conditions(handle)->original : handle;
}

static const Value *source(const Value *handle) {
    return rights(handle) == DB_TX ? &cells(handle)[1] : original(handle);
}

static bool protected(const Value *handle) {
    return cells(source(handle))[1].bits != 0;
}

static int restore_authority(State *s, void *unused, void *payload) {
    Value *meta = payload;
    (void)unused;
    s->authority = (Value *)(uintptr_t)meta->bits;
    replace(meta, (Value){0});
    return OK;
}

int rt_authority(State *s, Value *node, Value *handle, Value *meta) {
    if (!handle->owner || rights(handle) == DB_TX) return failure(s, E_DENIED);
    *meta = retain(*handle);
    meta->bits = (uintptr_t)s->authority;
    s->authority = meta;
    rt_track(s, node, meta, restore_authority);
    return OK;
}

static bool accepts(State *s, Condition condition, Value key) {
    if (!condition.predicate || !s->frame || s->stack > s->frame->stack_limit ||
        condition.stack > s->frame->stack_limit - s->stack) return false;
    Value answer = {0};
    return !condition.predicate(s, &answer, &key) && answer.bits == 1;
}

static bool permits(State *s, const Value *handle, const Value *db, bool write, Value key) {
    const Value *grant = original(handle);
    if (grant->owner != db->owner) return false;
    switch (rights(grant)) {
    case DB_FULL: return true;
    case DB_READER: case DB_ROWS: return !write;
    case DB_HANDLE:
        return !write && s->request && s->request->grant && !s->request->revoked &&
               s->request->source == db->owner && (uint64_t)grant->length == s->request->grant &&
               (uint32_t)key.bits == (uint32_t)((uint64_t)grant->stride >> 8);
    case DB_FILTERED: {
        Condition first = {(Entry)(uintptr_t)grant->length, (uint64_t)grant->stride >> 8};
        if (write || !accepts(s, first, key)) return false;
        if (grant != handle) {
            const Condition *list = conditions(handle)->extra;
            for (int64_t i = 0; i < handle->length; ++i)
                if (!accepts(s, list[i], key)) return false;
        }
        return true;
    }
    default: return false;
    }
}

static bool authorized(State *s, Value *handle, bool write, Value key) {
    const Value *db = source(handle);
    if (s->request && (s->request->source != db->owner || write || !protected(db))) return false;
    if (!permits(s, rights(handle) == DB_TX ? db : handle, db, write, key)) return false;
    for (Value *v = s->authority; v; v = (Value *)(uintptr_t)v->bits)
        if (!permits(s, v, db, write, key)) return false;
    return true;
}

static int database(State *s, Value *dst, Value *parent) {
    Value result = {0};
    if (allocate_value(s, &result, 2, LIST | STR)) return ERROR;
    Value *slots = cells(&result);
    slots[0] = parent ? retain(cells(parent)[0]) : (Value){0};
    slots[1] = parent ? retain(*parent) : (Value){0};
    set_managed_count(result.owner, 2);
    result.stride = parent ? DB_TX : DB_FULL;
    replace(dst, result);
    return OK;
}

int rt_db_new(State *s, Value *dst) {
    if (s->authority || s->request) return failure(s, E_DENIED);
    return database(s, dst, NULL);
}

int rt_db_begin(State *s, Value *dst, Value *db) {
    if (rights(db) != DB_FULL || protected(db) || !authorized(s, db, true, number(0)) ||
        allocation_region(db->owner) != s->region) return failure(s, E_DENIED);
    return database(s, dst, db);
}

int rt_db_commit(State *s, Value *unused, Value *tx) {
    (void)unused;
    if (rights(tx) != DB_TX || protected(tx) || !authorized(s, tx, true, number(0)) ||
        allocation_region(tx->owner) != s->region || allocation_region(source(tx)->owner) != s->region)
        return failure(s, E_DENIED);
    replace(cells(source(tx)), retain(cells(tx)[0]));
    return OK;
}

void rt_db_only(State *s, Value *dst, Value *db) {
    (void)s;
    Value result = retain(*db);
    if (rights(&result) == DB_FULL) result.stride = DB_READER;
    else if (rights(&result) == DB_TX) result.stride = DB_KINDS;
    replace(dst, result);
}

int rt_db_restrict(State *s, Value *dst, Value *db, Entry condition, unsigned stack) {
    if (!db->owner || !condition) return failure(s, E_DENIED);
    if (rights(db) == DB_READER) {
        Value result = retain(*db);
        result.stride = ((int64_t)stack << 8) | DB_FILTERED;
        result.length = (int64_t)(uintptr_t)condition;
        replace(dst, result);
        return OK;
    }
    const Value *base = original(db);
    if (rights(base) != DB_FILTERED) return failure(s, E_DENIED);
    size_t count = base == db ? 0 : (size_t)db->length;
    if (count >= MAX_HEAP / sizeof(Condition)) return failure(s, E_MEMORY);
    Value result = {0};
    size_t bytes = sizeof(Conditions) + (count + 1) * sizeof(Condition);
    if (allocate_value(s, &result, (bytes + sizeof(Value) - 1) / sizeof(Value), LIST | STR))
        return ERROR;
    Conditions *list = conditions(&result);
    list->original = retain(*base);
    set_managed_count(result.owner, 1);
    if (count) move_bytes(list->extra, conditions(db)->extra, count * sizeof(Condition));
    list->extra[count] = (Condition){condition, stack};
    result.length = (int64_t)count + 1;
    result.stride = DB_COMPOSED;
    replace(dst, result);
    return OK;
}

static size_t lower_bound(const uint64_t *rows, size_t length, size_t width, uint64_t key) {
    size_t begin = 0, end = length;
    while (begin < end) {
        size_t middle = (begin + end) / 2;
        if (rows[middle * width] < key) begin = middle + 1;
        else end = middle;
    }
    return begin;
}

int rt_db_read(State *s, Value *dst, Value *handle, Value *key, unsigned count) {
    if (!count || count > DB_MAX_FIELDS || protected(handle) || !authorized(s, handle, false, *key))
        return failure(s, E_DENIED);
    Value table = cells(original(handle))[0];
    size_t width = (size_t)count + 1, length = (size_t)table.length;
    if (length && (size_t)table.stride != width) return failure(s, E_DENIED);
    const uint64_t *rows = (const uint64_t *)(uintptr_t)table.bits;
    uint32_t id = (uint32_t)key->bits;
    size_t i = lower_bound(rows, length, width, id);
    if (i == length || rows[i * width] != id) return failure(s, R_ABSENT);
    for (unsigned j = 0; j < count; ++j) replace(&dst[j], number(rows[i * width + 1 + j]));
    return OK;
}

static bool writable_table(State *s, Value *table, size_t width, size_t count) {
    size_t row = width * sizeof(uint64_t);
    if (count > MAX_HEAP / row) return false;
    Allocation *old = table->owner;
    if (old && exclusive_owner(old) && count * row <= payload_bytes(old)) return true;
    size_t capacity = count + count / 2;
    if (block_bytes(capacity * row) > available_heap(s)) capacity = count;
    Allocation *fresh = acquire(s, capacity * row);
    if (!fresh && capacity > count) fresh = acquire(s, count * row);
    if (!fresh) return false;
    if (old) move_bytes(fresh->data, old->data, (size_t)table->length * row);
    Value result = {(uintptr_t)fresh->data, fresh, table->length, (int64_t)width};
    replace(table, result);
    return true;
}

int rt_db_write(State *s, Value *key, Value *handle, Value *values, unsigned count) {
    if (!count || count > DB_MAX_FIELDS || protected(handle) || !authorized(s, handle, true, *key) ||
        allocation_region(handle->owner) != s->region)
        return failure(s, E_DENIED);
    Value *table = cells(handle);
    size_t width = (size_t)count + 1, length = (size_t)table->length;
    if (length && (size_t)table->stride != width) return failure(s, E_DENIED);
    uint64_t *rows = (uint64_t *)(uintptr_t)table->bits;
    uint32_t id = (uint32_t)key->bits;
    size_t i = lower_bound(rows, length, width, id);
    bool insert = i == length || rows[i * width] != id;
    if (!writable_table(s, table, width, length + insert)) return failure(s, E_MEMORY);
    rows = (uint64_t *)(uintptr_t)table->bits;
    if (insert) {
        for (size_t j = length * width; j > i * width; --j) rows[j - 1 + width] = rows[j - 1];
        rows[i * width] = id;
        ++table->length;
    }
    for (unsigned j = 0; j < count; ++j) rows[i * width + 1 + j] = values[j].bits;
    return OK;
}

int rt_db_protect(State *s, Value *dst, Value *db, Entry rule, unsigned layout, unsigned stack) {
    if (rights(db) != DB_FULL || protected(db) || s->authority || s->request || !rule)
        return failure(s, E_DENIED);
    unsigned count = 1 + (layout & 63), key = (layout >> 6) & 63;
    unsigned owner = (layout >> 12) & 63, tenant = (layout >> 18) & 63;
    unsigned viewer = 1 + (layout >> 24);
    if (key >= count || owner >= count || tenant >= count || viewer + count > DB_MAX_FIELDS)
        return failure(s, E_DENIED);
    Value table = cells(db)[0];
    if (table.length && table.stride != count + 1) return failure(s, E_DENIED);
    const uint64_t *row = (const uint64_t *)(uintptr_t)table.bits;
    for (int64_t j = 0; j < table.length; ++j, row += count + 1)
        if ((uint32_t)row[1 + key] != row[0]) return failure(s, E_DENIED);
    cells(db)[1] = (Value){.bits = (uintptr_t)rule, .length = layout, .stride = stack};
    Value result = retain(*db);
    result.stride = DB_ROWS;
    replace(dst, result);
    return OK;
}

void rt_db_cap(State *s, Value *dst, Value *db, Value *key) {
    const Value *base = source(db);
    Value handle = retain(*base);
    handle.stride = ((int64_t)(uint32_t)key->bits << 8) | DB_HANDLE;
    handle.length = 0;
    const Request *request = s->request;
    if (request && request->source == base->owner && !request->revoked && protected(db) &&
        authorized(s, db, false, *key))
        handle.length = (int64_t)request->grant;
    replace(dst, handle);
}

int rt_db_open(State *s, Value *dst, Value *handle, Value *unused, unsigned count) {
    (void)unused;
    const Request *request = s->request;
    if (!request || request->source != handle->owner || rights(handle) != DB_HANDLE ||
        !request->principal || !request->grant) return failure(s, E_DENIED);
    if (request->revoked) return failure(s, E_REVOKED);
    uint32_t key = (uint32_t)((uint64_t)handle->stride >> 8);
    Value id = number((uint64_t)(int64_t)(int32_t)key);
    if (!authorized(s, handle, false, id)) return failure(s, E_DENIED);
    Value rule = cells(handle)[1], table = cells(handle)[0];
    unsigned layout = (unsigned)rule.length, viewer = 1 + (layout >> 24);
    if (!rule.bits || viewer != request->count || count != 1 + (layout & 63) ||
        count + viewer > DB_MAX_FIELDS || table.stride != count + 1 || !s->frame ||
        s->stack > s->frame->stack_limit || (size_t)rule.stride > s->frame->stack_limit - s->stack)
        return failure(s, E_DENIED);
    size_t length = (size_t)table.length;
    const uint64_t *rows = (const uint64_t *)(uintptr_t)table.bits;
    size_t i = lower_bound(rows, length, count + 1, key);
    if (i == length) return failure(s, E_DENIED);
    const uint64_t *row = rows + i * (count + 1);
    unsigned tenant = (layout >> 18) & 63;
    if (row[0] != key || tenant >= count || (uint32_t)row[1 + tenant] != (uint32_t)request->tenant)
        return failure(s, E_DENIED);
    Value args[DB_MAX_FIELDS], answer = {0};
    for (unsigned j = 0; j < viewer; ++j) args[j] = request->principal[j];
    for (unsigned j = 0; j < count; ++j) args[viewer + j] = number(row[1 + j]);
    Entry predicate = (Entry)(uintptr_t)rule.bits;
    if (predicate(s, &answer, args) || !answer.bits) return failure(s, E_DENIED);
    for (unsigned j = 0; j < count; ++j) replace(&dst[j], args[viewer + j]);
    return OK;
}
