/* Shared layout-specialized growth and compaction. */
static int grow_native(State *s, PackedList *v, Type type) {
    Swiss *old = native_swiss(v);
    PackedList next = {0};
    if (allocate_native_table(s, &next, type, 2 * (old->mask + 1), old->seed)) return ERROR;
    Swiss *t = native_swiss(&next);
    for (uint32_t i = native_table_next(old, type, 0); i < old->used; i = native_table_next(old, type, i + 1)) {
        uint64_t hash = native_table_hash(t, type, native_table_read(old, type, i, false));
        uint32_t pos = native_insert_position(t, type, table_vacant(t, hash), hash);
        move_native_entry(t, pos, old, i, type, false);
    }
    next.length = v->length;
    release_unique_packed(*v);
    *v = next;
    return OK;
}

static void compact_native_ordered(Swiss *t, Type type) {
    uint32_t written = 0;
    for (uint32_t i = native_table_next(t, type, 0); i < t->used; i = native_table_next(t, type, i + 1)) {
        if (written != i) move_native_entry(t, written, t, i, type, false);
        ++written;
    }
    t->used = 0;
    reset_table_control(t, (type & FLAT_TABLE) != 0);
    for (uint32_t i = 0; i < written; ++i) {
        uint64_t hash = native_table_hash(t, type, native_table_read(t, type, i, false));
        native_insert_position(t, type, table_vacant(t, hash), hash);
    }
}

static void compact_native_flat(Swiss *t, Type type) {
    for (uint32_t i = 0; i < t->used; ++i)
        set_control(t, i, t->control[i] < CTRL_EMPTY ? CTRL_DELETED : CTRL_EMPTY);
    t->deleted = 0;
    for (uint32_t i = 0; i < t->used; ++i) {
        while (t->control[i] == CTRL_DELETED) {
            uint64_t hash = native_table_hash(t, type, native_table_read(t, type, i, false));
            uint32_t slot = table_vacant(t, hash);
            if (slot != i) {
                bool swap = t->control[slot] == CTRL_DELETED;
                move_native_entry(t, slot, t, i, type, swap);
                if (!swap) set_control(t, i, CTRL_EMPTY);
            }
            set_control(t, slot, (unsigned char)(hash >> 57));
        }
    }
}

static int prepare_native_insert(State *s, PackedList *v, Type type, uint32_t *slot, uint64_t hash) {
    Swiss *t = native_swiss(v);
    uint32_t capacity = t->mask + 1;
    if (v->length >= table_limit(capacity)) {
        if (grow_native(s, v, type)) return ERROR;
    } else {
        bool packed = !(type & FLAT_TABLE) && t->used == capacity;
        bool crowded = (uint32_t)v->length + t->deleted >= table_limit(capacity);
        if (!packed && (!crowded || t->control[*slot] == CTRL_DELETED ||
            (t->deleted < capacity / 16 && (uint32_t)v->length + t->deleted < t->mask))) return OK;
        if (type & FLAT_TABLE) compact_native_flat(t, type);
        else compact_native_ordered(t, type);
    }
    *slot = table_vacant(native_swiss(v), hash);
    return OK;
}

static void erase_native_entry(PackedList *v, Swiss *t, Type type, TableHit hit) {
    if (!(type & FLAT_TABLE)) table_dead(t)[hit.position / 64] |= UINT64_C(1) << (hit.position % 64);
    if (table_can_empty(t, hit.slot)) set_control(t, hit.slot, CTRL_EMPTY);
    else {
        ++t->deleted;
        set_control(t, hit.slot, CTRL_DELETED);
    }
    if (!--v->length) {
        reset_table_control(t, (type & FLAT_TABLE) != 0);
        if (!(type & FLAT_TABLE)) t->used = 0;
    }
}
